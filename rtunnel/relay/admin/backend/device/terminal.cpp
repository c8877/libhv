// Web 终端（direct 免密）：浏览器 xterm.js ↔ WebSocket ↔ admin 作为 RTNP client
// 直连本机 relay，OPEN_SHELL 由 agent forkpty 起 shell。
// 只有一种实现：不 fork ssh、不起 A 子进程、不经手密码。
#include "rtnp/codec.hpp"
#include "core/admin_server.hpp"
#include "common/logging.hpp"

#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/ioctl.h>

struct TerminalSession {
    explicit TerminalSession(const AdminDeps& d) : deps(d) {}
    AdminDeps           deps;                 // 依赖包（内含 core 保活）
    TerminalHub*        hub = nullptr;
    WebSocketChannelPtr  ws;
    hio_t*               link_io = nullptr;   // 到 relay 的 RTNP 连接
    rtnp::Decoder        in;
    uint32_t             sid = 0;
    std::string          devid;
    std::string          actor;               // 管理台账号（用于并发限制）
    bool                 closed = false;
    rtnp::Buffer         pending_input;       // OPEN_OK 前的输入先缓冲
};

static void sessionClose(TerminalSession* s) {
    if (s->closed) return;
    s->closed = true;
    if (s->link_io) {
        hio_close(s->link_io);
        s->link_io = nullptr;
    }
    writeAudit(s->deps, "operator", "terminal.close", s->devid);
}

// ---------------------------------------------------------------- direct：RTNP client 直连 relay

static void directConnectCb(hio_t* io) {
    auto* s = (TerminalSession*)hio_context(io);
    if (s == NULL) return;
    if (hio_error(io) != 0) {
        if (s->ws && s->ws->isConnected()) s->ws->close();
        return;
    }
    rtnp::Writer w;
    w.u8(rtnp::ROLE_CLIENT);
    w.u8(rtnp::VERSION);
    w.str("rtunnel-admin/1");
    w.u32(0);
    rtnp::send(io, rtnp::HELLO, 0, w.data, (uint16_t)w.len);
}

static void directCloseCb(hio_t* io) {
    auto* s = (TerminalSession*)hio_context(io);
    if (s) {
        logf_w_("[terminal] direct link closed devid=%s error=%d", s->devid.c_str(), hio_error(io));
        if (s->ws && s->ws->isConnected()) s->ws->close();
    }
}

static void directFrame(TerminalSession* s, rtnp::Frame* f) {
    switch (f->type) {
    case rtnp::HELLO_ACK: {
        rtnp::Writer w;
        // 身份固定为管理台内部代理：浏览器传的 user 一律忽略
        const std::string& secret = s->deps.cfg->proxy_secret;
        w.str("console");
        w.u8(secret.empty() ? 0 : 3);
        w.str(secret.c_str());
        rtnp::send(s->link_io, rtnp::AUTH, 0, w.data, (uint16_t)w.len);
        return;
    }
    case rtnp::AUTH_OK: {
        rtnp::Writer w;
        w.str(s->devid.c_str());
        w.u16(0);
        rtnp::send(s->link_io, rtnp::OPEN, 1, w.data, (uint16_t)w.len, rtnp::OPEN_SHELL);
        s->sid = 1;
        return;
    }
    case rtnp::OPEN_OK:
        // shell 就绪：把 OPEN 完成前缓冲的输入补发出去
        if (s->pending_input.len > 0) {
            rtnp::send(s->link_io, rtnp::DATA, s->sid, s->pending_input.data, (uint16_t)s->pending_input.len);
            s->pending_input.clear();
        }
        return;
    case rtnp::OPEN_FAIL: {
        std::string msg = "open failed";
        if (f->payload && f->len > 4) msg.assign((const char*)f->payload + 4, f->len - 4);
        if (s->ws && s->ws->isConnected()) {
            s->ws->send("OPEN_FAIL: " + msg + "\r\n");
            s->ws->close();
        }
        return;
    }
    case rtnp::DATA:
        if (s->ws && f->len > 0) s->ws->send(std::string((const char*)f->payload, f->len));
        return;
    case rtnp::CLOSE:
    case rtnp::RESET:
        if (s->ws && s->ws->isConnected()) s->ws->close();
        return;
    case rtnp::PING:
        rtnp::send(s->link_io, rtnp::PONG, 0, f->payload, f->len);
        return;
    case rtnp::AUTH_FAIL:
    case rtnp::ERROR:
        if (s->ws && s->ws->isConnected()) s->ws->close();
        return;
    default:
        return;
    }
}

static void directReadCb(hio_t* io, void* buf, int readbytes) {
    auto* s = (TerminalSession*)hio_context(io);
    if (s == NULL || readbytes <= 0) return;
    if (s->in.append(buf, (size_t)readbytes) != 0) { hio_close(io); return; }
    for (;;) {
        rtnp::Frame f;
        int rc = s->in.next(f);
        if (rc == 0) return;
        if (rc < 0) { hio_close(io); return; }
        directFrame(s, &f);
        if (s->closed || hio_is_closed(io)) return;
    }
}

static void directOpen(TerminalSession* s) {
    // 和 WebSocket 绑在同一个 worker loop：admin 有多个 HTTP worker 时，
    // 终端链路的回调与 ws 收发必须同线程，避免跨线程改 link_io/closed。
    hloop_t* loop = (s->ws && s->ws->io()) ? hevent_loop(s->ws->io()) : NULL;
    if (loop == NULL) {
        if (s->ws && s->ws->isConnected()) s->ws->close();
        return;
    }
    s->link_io = hloop_create_tcp_client(loop, "127.0.0.1", s->deps.cfg->shell_relay_port,
                                         directConnectCb, directCloseCb);
    if (s->link_io == NULL) {
        if (s->ws && s->ws->isConnected()) s->ws->close();
        return;
    }
    hio_set_context(s->link_io, s);
    hio_setcb_read(s->link_io, directReadCb);
    hio_read(s->link_io);
}

// ---------------------------------------------------------------- ws 回调

void adminWsOpen(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req) {
    // WS 升级不走 HTTP preprocessor。前端会把最近一次页面请求的 rid 放进 query，
    // 校验通过就沿用（页面请求 → WS 建流 → 设备 OPEN 同一个 id），否则新生成。
    std::string rid_from_client;
    for (const auto& kv : req->query_params) {
        if (kv.first == "rid") rid_from_client = kv.second;
    }
    requestIdRef() = validRequestId(rid_from_client) ? rid_from_client : newRequestId();
    logf_("[http] rid=%s WS %s 101 ip=%s", requestIdRef().c_str(), req->path.c_str(),
          req->client_addr.ip.c_str());
    if (req->path.compare(0, 8, "/device/") == 0) {
        handleDeviceWsOpenIn(d, channel, req);
        return;
    }
    if (req->path.compare(0, 8, "/ws/tty/") == 0) {
        // 缺少 /<alias> 时鉴权不会执行，必须显式断开，避免留下空连接
        if (!handleTtyWsOpenIn(d, channel, req)) channel->close();
        return;
    }
    if (req->path.compare(0, 7, "/ws/fs/") == 0) {
        handleFsWsOpenIn(d, channel, req);
        return;
    }
    if (req->path.compare(0, 8, "/ws/svc/") == 0) {
        handleSvcWsOpenIn(d, channel, req);
        return;
    }
    if (req->path.compare(0, 15, "/ws/plugin-rpc/") == 0) {
        if (!handlePluginRpcWsOpenIn(d, channel, req)) channel->close();
        return;
    }
    if (req->path.compare(0, 11, "/ws/plugin/") == 0) {
        // 缺少 /<plugin>/<op> 时鉴权不会执行，必须显式断开，避免留下空连接
        if (!handlePluginWsOpenIn(d, channel, req)) channel->close();
        return;
    }
    // WebSocket 用会话 Cookie 鉴权；devid 由 query 指定，身份固定为管理台内部代理
    std::string devid;
    for (const auto& kv : req->query_params) {
        if (kv.first == "devid") devid = kv.second;
    }
    std::string role;
    AdminActor actor;
    if (!wsAuthorizeIn(d, req, actor, role)) {
        logf_w_("[terminal] reject: unauthorized (devid=%s)", devid.c_str());
        channel->close();
        return;
    }
    {
        int maxs = d.settings->intOf("term.max_sessions", 4);
        int cur = 0;
        std::lock_guard<std::mutex> lk(d.terminal->mu);
        for (auto& kv : d.terminal->sessions)
            if (kv.second && kv.second->actor == actor.username) cur++;
        if (cur >= maxs) {
            logf_w_("[terminal] reject: too many sessions for %s", actor.username.c_str());
            channel->close();
            return;
        }
    }
    if (!hasPermIn(d, "device.terminal") || !ownsDevidIn(d, devid)) {
        logf_w_("[terminal] reject: unauthorized (devid=%s)", devid.c_str());
        channel->close();
        return;
    }
    if (devid.empty()) {
        logf_w_("[terminal] reject: bad devid");
        channel->close();
        return;
    }
    writeAudit(d, role, "terminal.open", devid);

    auto s = std::make_shared<TerminalSession>(d);
    s->actor = actor.username;
    s->hub = d.terminal;
    s->ws = channel;
    s->devid = devid;
    {
        std::lock_guard<std::mutex> lk(d.terminal->mu);
        d.terminal->sessions[channel.get()] = s;
    }
    registerConsoleWsOf(d, channel, actor, "terminal");

    directOpen(s.get());
}

void adminWsMessage(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg) {
    if (handlePluginRpcWsMessageIn(d, channel, msg)) return;
    if (handlePluginWsMessageIn(d, channel, msg)) return;
    if (handleTtyWsMessageIn(d, channel, msg)) return;
    if (handleAgentWsMessageIn(d, channel, msg)) return;
    if (handleDeviceWsMessageIn(d, channel, msg)) return;
    std::shared_ptr<TerminalSession> s;
    {
        std::lock_guard<std::mutex> lk(d.terminal->mu);
        auto it = d.terminal->sessions.find(channel.get());
        if (it == d.terminal->sessions.end()) return;
        s = it->second;
    }
    if (!s) return;

    // 控制消息（JSON）与原始键盘输入分离
    if (msg.compare(0, 7, "{\"type\"") == 0) {
        if (msg.find("\"resize\"") != std::string::npos) {
            int cols = 80, rows = 24;
            if (sscanf(msg.c_str(), "{\"type\":\"resize\",\"cols\":%d,\"rows\":%d", &cols, &rows) == 2) {
                rtnp::Writer w;
                w.u16((uint16_t)cols);
                w.u16((uint16_t)rows);
                rtnp::send(s->link_io, rtnp::RESIZE, s->sid, w.data, (uint16_t)w.len);
            }
        }
        return;
    }
    if (s->link_io && !msg.empty()) {
        if (s->sid == 0) {
            // OPEN_OK 前不允许发 DATA（sid=0 会被 relay 判协议错误），先缓冲
            s->pending_input.append(msg.data(), msg.size());
        } else {
            rtnp::send(s->link_io, rtnp::DATA, s->sid, msg.data(), (uint16_t)msg.size());
        }
    }
}

void adminWsClose(const AdminDeps& d, const WebSocketChannelPtr& channel) {
    unregisterConsoleWsOf(d, channel.get());
    if (handlePluginRpcWsCloseIn(d, channel)) return;
    if (handlePluginWsCloseIn(d, channel)) return;
    if (handleTtyWsCloseIn(d, channel)) return;
    if (handleAgentWsCloseIn(d, channel)) return;
    if (handleDeviceWsCloseIn(d, channel)) return;
    std::shared_ptr<TerminalSession> s;
    {
        std::lock_guard<std::mutex> lk(d.terminal->mu);
        auto it = d.terminal->sessions.find(channel.get());
        if (it == d.terminal->sessions.end()) return;
        s = it->second;
        d.terminal->sessions.erase(it);
    }
    sessionClose(s.get());
}

// start() 里调用：绑定 ws 回调
void AdminServer::initTerminal() {
    server_.ws = &ws_service_;
    ws_service_.onopen = [this](const WebSocketChannelPtr& c, const HttpRequestPtr& r) {
        adminWsOpen(deps(), c, r);
    };
    ws_service_.onmessage = [this](const WebSocketChannelPtr& c, const std::string& m) {
        adminWsMessage(deps(), c, m);
    };
    ws_service_.onclose = [this](const WebSocketChannelPtr& c) { adminWsClose(deps(), c); };
}

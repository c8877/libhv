// 管理台串口 WebSocket 调试
#include "core/admin_server.hpp"
#include "device/proxy_util.hpp"
#include "cpputil/json.hpp"
#include "common/logging.hpp"
#include "util/base64.h"

#include <atomic>
#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

using nlohmann::json;

namespace {

struct TtyWsSession {
    WebSocketChannelPtr ws;
    int fd = -1;
    bool readonly = false;
    std::thread th;
    std::atomic<bool> closed{false};
    FILE* cap = nullptr;
    std::mutex cap_mu;
    std::string file;
};

std::mutex g_tty_mu;
std::map<hv::WebSocketChannel*, std::shared_ptr<TtyWsSession>> g_tty_ws;

// 与写日志时一致：非 [A-Za-z0-9_-.\\] 一律替换为 '_'
std::string ttySafePart(const std::string& s) {
    std::string out = s;
    for (char& c : out)
        if (!(isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.')) c = '_';
    return out;
}

void capWrite(TtyWsSession* s, const char* dir, const unsigned char* p, size_t n) {
    if (!s->cap) return;
    std::lock_guard<std::mutex> lk(s->cap_mu);
    std::string data = hv::Base64Encode(p, (unsigned)n);
    fprintf(s->cap, "{\"ts\":%lld,\"dir\":\"%s\",\"len\":%zu,\"data\":\"%s\"}\n",
            (long long)time(NULL) * 1000, dir, n, data.c_str());
    fflush(s->cap);
}

} // namespace

bool handleTtyWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req) {
    // /ws/tty/<devid>/<alias>
    std::string rest = req->path.substr(8);
    size_t s1 = rest.find('/');
    if (s1 == std::string::npos) return false;
    std::string devid = urlDecode(rest.substr(0, s1));
    std::string alias = urlDecode(rest.substr(s1 + 1));
    size_t q = alias.find('?');
    if (q != std::string::npos) alias = alias.substr(0, q);
    AdminActor actor;
    std::string role;
    if (!wsAuthorizeIn(d, req, actor, role) || !ownsDevidIn(d, devid) ||
        !(hasPermIn(d, "device.tty.read") || hasPermIn(d, "device.tty.write"))) {
        channel->close();
        return true;
    }
    std::string path, parity;
    int baud = 115200, db = 8, stop = 1;
    bool enabled = false;
    if (!d.db->ttyResolve(devid, alias, path, baud, db, parity, stop, enabled) || !enabled) {
        channel->send("{\"op\":\"error\",\"msg\":\"tty not available\"}");
        channel->close();
        return true;
    }
    bool monitor = req->GetParam("monitor") == "1";
    bool takeover = req->GetParam("takeover") == "1";
    bool can_write = hasPermIn(d, "device.tty.write");
    if (monitor && takeover) {
        channel->send("{\"op\":\"error\",\"msg\":\"monitor 与 takeover 不能同时使用\"}");
        channel->close();
        return true;
    }
    if (takeover && !can_write) {
        channel->send("{\"op\":\"error\",\"msg\":\"takeover requires tty write\"}");
        channel->close();
        return true;
    }
    uint16_t flags = rtnp::OPEN_TTY;
    if (monitor) {
        flags |= rtnp::OPEN_TTY_MONITOR;
    } else if (!can_write) {
        // 只有 tty.read：打开只读串口，agent 侧丢弃写方向
        flags |= rtnp::OPEN_TTY_RDONLY;
    }
    if (takeover) flags |= rtnp::OPEN_TTY_TAKEOVER;
    std::string err;
    int fd = openTtyStream(proxyDepsOf(d), devid, path, baud, db, parity.empty() ? 'N' : parity[0], stop,
                          flags, err);
    if (fd < 0) {
        channel->send("{\"op\":\"error\",\"msg\":\"" + err + "\"}");
        channel->close();
        return true;
    }
    auto s = std::make_shared<TtyWsSession>();
    s->ws = channel;
    s->fd = fd;
    s->readonly = monitor || !can_write;
    if (!d.cfg->file_dir.empty()) {
        mkdir(d.cfg->file_dir.c_str(), 0755);
        std::string dir = d.cfg->file_dir + "/ttylogs";
        mkdir(dir.c_str(), 0755);
        char ts[32];
        snprintf(ts, sizeof(ts), "%lld", (long long)time(NULL));
        std::string safe = ttySafePart(devid) + "-" + ttySafePart(alias);
        std::string fn = "tty-" + safe + "-" + ts + ".jsonl";
        s->cap = fopen((dir + "/" + fn).c_str(), "w");
        if (s->cap) s->file = fn;
    }
    channel->send("{\"op\":\"open_ok\",\"readonly\":" + std::string(s->readonly ? "true" : "false") +
                  ",\"file\":\"" + s->file + "\"}");
    {
        std::lock_guard<std::mutex> lk(g_tty_mu);
        g_tty_ws[channel.get()] = s;
    }
    registerConsoleWsOf(d, channel, actor, "tty");
    writeAudit(d, actor.username, takeover ? "tty.takeover" : monitor ? "tty.monitor" : "tty.debug_open",
          devid + " " + path);
    s->th = std::thread([s, channel, devid, path]() {
        uint8_t t; uint32_t sid; std::string p;
        while (!s->closed.load()) {
            if (!recvFrame(s->fd, t, sid, p)) break;
            if (t == 0x13 && !p.empty()) {
                sendWindow(s->fd, 1, (uint32_t)p.size());
                capWrite(s.get(), "rx", (const unsigned char*)p.data(), p.size());
                channel->send(p, WS_OPCODE_BINARY);
            } else if (t == 0x15 || t == 0x16) {
                break;
            }
        }
        s->closed = true;
        if (s->cap) { fclose(s->cap); s->cap = nullptr; }
        channel->close();
        logf_("[tty] debug closed %s %s", devid.c_str(), path.c_str());
    });
    s->th.detach();
    return true;
}

bool handleTtyWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg) {
    std::shared_ptr<TtyWsSession> s;
    {
        std::lock_guard<std::mutex> lk(g_tty_mu);
        auto it = g_tty_ws.find(channel.get());
        if (it == g_tty_ws.end()) return false;
        s = it->second;
    }
    auto j = json::parse(msg, nullptr, false);
    if (j.is_discarded() || j.value("op", "") != "write") return true;
    if (s->readonly) return true;
    std::string enc = j.value("data", "");
    std::string data = hv::Base64Decode(enc.c_str(), (unsigned)enc.size());
    if (!data.empty() && !s->closed.load()) {
        sendData(s->fd, 1, data);
        capWrite(s.get(), "tx", (const unsigned char*)data.data(), data.size());
    }
    return true;
}

bool handleTtyWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel) {
    std::shared_ptr<TtyWsSession> s;
    {
        std::lock_guard<std::mutex> lk(g_tty_mu);
        auto it = g_tty_ws.find(channel.get());
        if (it == g_tty_ws.end()) return false;
        s = it->second;
        g_tty_ws.erase(it);
    }
    s->closed = true;
    if (s->cap) { fclose(s->cap); s->cap = nullptr; }
    if (s->fd >= 0) { close(s->fd); s->fd = -1; }
    return true;
}

void adminTtyLogDownload(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string name = ctx->param("name");
    if (name.empty() || name.find('/') != std::string::npos || name.find("..") != std::string::npos ||
        d.cfg->file_dir.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad name\"}");
        return;
    }
    // 文件名是 tty-<devid>-<alias>-<ts>.jsonl：受限账号只能下载自己设备的日志
    if (devScopeRestricted()) {
        bool ok = false;
        for (const auto& d : myDevidsOf(d)) {
            std::string prefix = "tty-" + ttySafePart(d) + "-";
            if (name.compare(0, prefix.size(), prefix) == 0) { ok = true; break; }
        }
        if (!ok) {
            ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
            ctx->send("{\"error\":\"设备不在授权范围内\"}");
            return;
        }
    }
    std::string path = d.cfg->file_dir + "/ttylogs/" + name;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { ctx->response->status_code = HTTP_STATUS_NOT_FOUND; ctx->send("{\"error\":\"not found\"}"); return; }
    std::string data;
    char buf[8192]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) data.append(buf, n);
    fclose(f);
    ctx->response->content_type = APPLICATION_OCTET_STREAM;
    ctx->response->headers["Content-Disposition"] = "attachment; filename=\"" + name + "\"";
    ctx->send(data);
}

void cleanupTtyLogsIn(const AdminDeps& d) {
    if (d.cfg->file_dir.empty()) return;
    std::string dir = d.cfg->file_dir + "/ttylogs";
    DIR* dp = opendir(dir.c_str());
    if (!dp) return;
    time_t cutoff = time(NULL) - 7 * 24 * 3600;
    struct dirent* e;
    while ((e = readdir(dp)) != NULL) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string p = dir + "/" + n;
        struct stat st{};
        if (stat(p.c_str(), &st) == 0 && st.st_mtime < cutoff) unlink(p.c_str());
    }
    closedir(dp);
}

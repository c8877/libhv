#include "relay_server.hpp"

#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/endpoint.hpp"
#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "common/token_util.hpp"
#include "relay_options.hpp"
#include "hsocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

#include <sys/resource.h>

// accept 回调拿不到 hio_context（新连接尚未挂对象），用进程内单例指针
static RelayServer* g_self = nullptr;

// ---------------------------------------------------------------- 回调薄封装

void RelayServer::readCb(hio_t* io, void* buf, int n) {
    auto* c = (RelayConn*)hio_context(io);
    if (c) c->server->onRead(c, buf, n);
}

void RelayServer::closeCb(hio_t* io) {
    auto* c = (RelayConn*)hio_context(io);
    if (c) c->server->onClose(c);
}

void RelayServer::acceptCb(hio_t* io) {
    if (g_self) g_self->onAccept(io);
}

void RelayServer::hsTimeoutCb(htimer_t* t) {
    auto* c = (RelayConn*)hevent_userdata(t);
    if (c) c->server->onHsTimeout(c);
}

void RelayServer::statsCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->onStats();
}

void RelayServer::tokenCutCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->tokenApplyCuts();
}

void RelayServer::tokenCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->tokenSweep();
}

void RelayServer::drainCb(htimer_t* t) {
    auto* self = (RelayServer*)hevent_userdata(t);
    if (self) self->onDrain(t);
}

void RelayServer::shutdownCb(hsignal_t* sig) {
    auto* self = (RelayServer*)hevent_userdata(sig);
    if (self) self->onShutdown((int)hevent_id(sig));
}

// ---------------------------------------------------------------- ACL

RelayConn* RelayServer::findClientByUser(const char* user) {
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role == rtnp::ROLE_CLIENT && c->authed && strcmp(c->user, user) == 0) return c;
    }
    return NULL;
}

void RelayServer::addPending(RelayConn* a, uint32_t a_sid, const char* devid, uint16_t port, uint16_t flags) {
    auto* p = new PendingOpen{};
    p->a = a;
    p->a_sid = a_sid;
    snprintf(p->devid, sizeof(p->devid), "%s", devid);
    p->port = port;
    p->flags = flags;
    p->deadline_ms = hloop_now_ms(loop) + 10000;
    p->next = pending;
    pending = p;
}

void RelayServer::completePending(const char* devid) {
    RelayConn* agent = findAgent(devid);
    if (agent == NULL) return;
    PendingOpen** pp = &pending;
    while (*pp) {
        PendingOpen* p = *pp;
        if (strcmp(p->devid, devid) != 0) { pp = &p->next; continue; }
        *pp = p->next;
        if (p->a == NULL || p->a->io == NULL || hio_is_closed(p->a->io)) { delete p; continue; }

        auto* s = new RelayStream{};
        s->a = p->a; s->a_sid = p->a_sid;
        s->c = agent; s->c_sid = ++agent->next_c_sid;
        s->port = p->port;
        s->kind = "shell";
        s->opened_at_ms = s->last_active_ms = hloop_now_ms(loop);
        s->next_a = p->a->streams; p->a->streams = s;
        s->next_c = agent->streams; agent->streams = s;

        rtnp::Writer w;
        w.u16(p->port);
        rtnp::send(agent->io, rtnp::OPEN, s->c_sid, w.data, (uint16_t)w.len, p->flags);
        logf_("[relay] OPEN_SHELL %s resumed (a_sid=%u c_sid=%u)", devid, s->a_sid, s->c_sid);
        delete p;
    }
}

void RelayServer::sweepPending() {
    uint64_t now = hloop_now_ms(loop);
    PendingOpen** pp = &pending;
    while (*pp) {
        PendingOpen* p = *pp;
        if (now < p->deadline_ms) { pp = &p->next; continue; }
        *pp = p->next;
        if (p->a && p->a->io && !hio_is_closed(p->a->io)) {
            sendErr(p->a->io, rtnp::OPEN_FAIL, p->a_sid, rtnp::TIMEOUT, "agent spawn timeout");
        }
        logf_e_("[relay] OPEN_SHELL %s: spawn timeout", p->devid);
        delete p;
    }
}

void RelayServer::sweepIdleAgents() {
    // agent 每 15s 发一次 PING，60s 没有任何帧就认为整机失联。
    // 没有这一步时 TCP 会一直挂着重传，管理台会把已经断电的设备显示成在线。
    static const uint64_t kIdleMs = 60000;
    uint64_t now = hloop_now_ms(loop);
    // hio_close 会同步触发 onClose 并 delete 连接，先收集再关闭
    std::vector<hio_t*> dead;
    std::vector<std::string> devids;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role != rtnp::ROLE_AGENT || !c->authed || c->io == NULL) continue;
        if (now < c->last_seen_ms || now - c->last_seen_ms < kIdleMs) continue;
        dead.push_back(c->io);
        devids.push_back(c->devid);
    }
    for (size_t i = 0; i < dead.size(); ++i) {
        logf_w_("[relay] agent idle timeout (60s), close: %s", devids[i].c_str());
        hio_close(dead[i]);
    }
}

void RelayServer::sweepStreams() {
    if (stream_idle_timeout_ms == 0) return;
    uint64_t now = hloop_now_ms(loop);
    // 先收集再删除：streamRemove 会同时改两侧链表
    std::vector<RelayStream*> dead;
    for (RelayConn* c = agents; c; c = c->reg_next) {
        for (RelayStream* s = c->streams; s; s = s->next_c) {
            if (now >= s->last_active_ms && now - s->last_active_ms >= stream_idle_timeout_ms) {
                dead.push_back(s);
            }
        }
    }
    for (auto* s : dead) {
        uint64_t idle_s = (now - s->last_active_ms) / 1000;
        logf_d_("[relay] stream idle %llus, reset: a=%s a_sid=%u c=%s c_sid=%u",
                (unsigned long long)idle_s, s->a ? s->a->user : "", s->a_sid,
                s->c ? s->c->devid : "", s->c_sid);
        if (s->a && s->a->io && !hio_is_closed(s->a->io)) {
            sendErr(s->a->io, rtnp::RESET, s->a_sid, rtnp::TIMEOUT, "stream idle timeout");
        }
        if (s->c && s->c->io && !hio_is_closed(s->c->io)) {
            sendErr(s->c->io, rtnp::RESET, s->c_sid, rtnp::TIMEOUT, "stream idle timeout");
        }
        ++stats.streams_idle_reset_total;
        s->a_closed = s->c_closed = 1;
        streamRemove(s);
    }
}

void RelayServer::dropPendingFor(RelayConn* a) {
    PendingOpen** pp = &pending;
    while (*pp) {
        PendingOpen* p = *pp;
        if (p->a == a) { *pp = p->next; delete p; }
        else pp = &p->next;
    }
}

void RelayServer::setGroupAcl(std::vector<GroupAclRule> rules, std::set<std::string> users,
                              std::set<long long> scoped_tokens,
                              std::map<std::string, long long> device_tenants) {
    acl_.set(std::move(rules), std::move(users), std::move(scoped_tokens), std::move(device_tenants));
}


// ---------------------------------------------------------------- relay 地址列表下发
// 状态在 RelayList（relay_list.hpp）：这里只负责「选连接、组帧、发送」。
bool RelayServer::sendRelayList(RelayConn* c) {
    if (c == NULL || c->io == NULL || c->role != rtnp::ROLE_AGENT) return false;
    if (!relay_list_.enabled()) return false;
    rtnp::Writer w;
    w.str(relay_list_.payload().c_str());
    return rtnp::send(c->io, rtnp::RELAY_LIST, 0, w.data, (uint16_t)w.len) == 0;
}

bool RelayServer::setRelayList(const std::string& servers, bool allow_leave, std::string& err) {
    return relay_list_.set(servers, allow_leave, err);
}

std::string RelayServer::relayListStatus() {
    std::vector<std::string> online;
    for (RelayConn* c = agents; c != NULL; c = c->reg_next) online.push_back(c->devid);
    return relay_list_.status(online);
}

bool RelayServer::sendRelayListJson(const char* devid, const std::string& json) {
    RelayConn* c = findAgent(devid);
    if (c == NULL || c->io == NULL || json.empty()) return false;
    rtnp::Writer w;
    w.str(json.c_str());
    return rtnp::send(c->io, rtnp::RELAY_LIST, 0, w.data, (uint16_t)w.len) == 0;
}

std::string RelayServer::relayListAcksJson() {
    return relay_list_.acksJson();
}

std::string RelayServer::onlineAgentDevids() {
    nlohmann::json arr = nlohmann::json::array();
    for (RelayConn* c = agents; c != NULL; c = c->reg_next) arr.push_back(c->devid);
    return arr.dump();
}

bool RelayServer::sendSysinfoReq(const char* devid, int mode) {
    RelayConn* a = findAgent(devid);
    if (!a || !a->io) return false;
    rtnp::Writer w;
    w.u8((uint8_t)mode);
    rtnp::send(a->io, rtnp::SYSINFO_REQ, 0, w.data, (uint16_t)w.len);
    return true;
}

std::vector<std::string> RelayServer::sampleDeviceMetrics(const std::vector<std::string>& devids,
                                                          uint64_t stale_ms) {
    std::vector<std::string> sent;
    uint64_t now = hloop_now_ms(loop);
    for (const auto& id : devids) {
        RelayConn* a = findAgent(id.c_str());
        if (!a || !a->io || a->role != rtnp::ROLE_AGENT || !a->authed) continue;
        auto mi = device_metrics.find(id);
        bool fresh = mi != device_metrics.end() && mi->second.cpu_usage >= 0 && mi->second.ts > 0 &&
                     now >= mi->second.ts && now - mi->second.ts < stale_ms;
        if (fresh) continue;
        int mode = sysinfo_cache.find(id) != sysinfo_cache.end() ? 1 : 0;
        rtnp::Writer w;
        w.u8((uint8_t)mode);
        if (rtnp::send(a->io, rtnp::SYSINFO_REQ, 0, w.data, (uint16_t)w.len) == 0)
            sent.push_back(id);
    }
    return sent;
}

std::vector<DeviceMetrics> RelayServer::deviceMetricsFor(const std::vector<std::string>& devids) {
    std::vector<DeviceMetrics> out;
    out.reserve(devids.size());
    for (const auto& id : devids) {
        auto it = device_metrics.find(id);
        if (it == device_metrics.end()) continue;
        out.push_back(it->second);
    }
    return out;
}

std::string RelayServer::sysinfoLastOf(const char* devid, bool* full, uint64_t* ts) {
    auto it = sysinfo_last.find(devid);
    if (it == sysinfo_last.end()) { if (full) *full = true; if (ts) *ts = 0; return std::string(); }
    if (full) *full = it->second.full;
    if (ts) *ts = it->second.ts;
    return it->second.json;
}

std::string RelayServer::sysinfoOf(const char* devid, uint64_t* ts) {
    auto it = sysinfo_cache.find(devid);
    if (it == sysinfo_cache.end()) { if (ts) *ts = 0; return std::string(); }
    if (ts) *ts = it->second.ts;
    return it->second.json;
}

void RelayServer::loadRevoked() {
    if (cert_dir.empty()) return;
    FILE* fp = fopen((cert_dir + "/revoked.txt").c_str(), "r");
    if (fp == NULL) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        std::string san(line);
        while (!san.empty() && (san.back() == '\n' || san.back() == '\r' || san.back() == ' ')) san.pop_back();
        if (!san.empty() && san[0] != '#' && !isRevoked(san)) revoked_sans.push_back(san);
    }
    fclose(fp);
    logf_("[relay] loaded %zu revoked identities", revoked_sans.size());
}

// 未认证连接超时：10s 内未走完 HELLO + AUTH 即回收，防半开连接占 fd
void RelayServer::onHsTimeout(RelayConn* c) {
    c->hs_timer = NULL;
    if (!c->authed) {
        logf_w_("[relay] handshake/auth timeout fd=%d", hio_fd(c->io));
        hio_close(c->io);
    }
}


// ---------------------------------------------------------------- 运维面

// 周期统计：连接数 / 活跃流（按 agent 侧计，避免双算）/ 累计字节
void RelayServer::onStats() {
    int nclient = 0, nagent = 0, nstream = 0;
    uint64_t in = 0, out = 0;
    for (RelayConn* c = conns; c; c = c->next_all) {
        if (c->role == rtnp::ROLE_AGENT) {
            nagent++;
            for (RelayStream* s = c->streams; s; s = s->next_c) nstream++;
        } else if (c->role == rtnp::ROLE_CLIENT) {
            nclient++;
        }
        in += c->bytes_in;
        out += c->bytes_out;
    }
    logf_("[relay] stats: agents=%d clients=%d streams=%d bytes_in=%llu bytes_out=%llu "
          "frames_in=%llu fwd=%llu auth_fail=%llu open_fail=%llu",
          nagent, nclient, nstream, (unsigned long long)in, (unsigned long long)out,
          (unsigned long long)stats.frames_in_total,
          (unsigned long long)stats.frames_forwarded_total,
          (unsigned long long)stats.auth_failed_total,
          (unsigned long long)stats.streams_open_failed_total);
}

void RelayServer::onDrain(htimer_t* timer) {
    if (conns && hloop_now_ms(loop) < drain_deadline) return;
    int left = 0;
    for (RelayConn* c = conns; c; c = c->next_all) left++;
    logf_("[relay] drain done (remaining=%d), exiting", left);
    htimer_del(timer);
    hloop_stop(loop);
}

// SIGTERM/SIGINT：停止 accept → 等现有连接收尾（--drain-timeout）→ 退出。
// 第二次信号立即退出。A/C 侧断线后按既有退避重连，无需额外通知。
void RelayServer::onShutdown(int signo) {
    if (draining) {
        logf_("[relay] signal %d again, force exit", signo);
        hloop_stop(loop);
        return;
    }
    draining = 1;
    logf_("[relay] signal %d: draining (stop accept, timeout %u ms)", signo, drain_timeout_ms);
    if (listenio) hio_close(listenio);
    if (conns == NULL) { hloop_stop(loop); return; }
    drain_deadline = hloop_now_ms(loop) + drain_timeout_ms;
    htimer_t* t = htimer_add(loop, drainCb, 100, INFINITE);
    hevent_set_userdata(t, this);
}

// ---------------------------------------------------------------- 入口

// 每个设备一条连接，10 万设备需要 10 万+ fd。默认 ulimit -n 往往是 1024，
// 第 1025 个 accept 就失败；这里主动抬到硬上限，抬不上去就明确报警，
// 而不是让连接在没有任何日志的情况下被拒。
static void raiseFdLimit() {
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0) return;
    const rlim_t want = 262144;
    if (rl.rlim_cur >= want) {
        fprintf(stderr, "[relay] fd limit %llu (ok)\n", (unsigned long long)rl.rlim_cur);
        return;
    }
    rlim_t target = want;
    if (rl.rlim_max != RLIM_INFINITY && rl.rlim_max < target) target = rl.rlim_max;
    if (target > rl.rlim_cur) {
        struct rlimit nl = rl;
        nl.rlim_cur = target;
        if (setrlimit(RLIMIT_NOFILE, &nl) == 0) {
            fprintf(stderr, "[relay] fd limit raised %llu -> %llu\n",
                    (unsigned long long)rl.rlim_cur, (unsigned long long)target);
            return;
        }
    }
    fprintf(stderr, "[relay] WARN fd limit is %llu; connections beyond it will fail. "
                    "Raise it: LimitNOFILE=%llu (systemd) or ulimit -n %llu\n",
            (unsigned long long)rl.rlim_cur, (unsigned long long)want, (unsigned long long)want);
}

int RelayServer::start(const RelayOptions& opts) {
    const std::string& host = opts.host;
    const int port = opts.port;
    allow_all = opts.allow_all ? 1 : 0;
    require_mtls = opts.tls_ca.empty() ? 0 : 1;
    data_plane_tls = !opts.tls_cert.empty() && !opts.tls_key.empty();
    security_profile_.store(opts.security_profile < 0 ? 0 : (opts.security_profile > 3 ? 3 : opts.security_profile));
    if (security_profile_.load() >= 2 && !data_plane_tls) {
        fprintf(stderr, "[relay] security profile %d requires --tls-cert/--tls-key; agents will be rejected\n",
                security_profile_.load());
    }
    if (security_profile_.load() == 3 && !require_mtls) {
        fprintf(stderr, "[relay] security profile 3 requires --tls-ca; agents will be rejected\n");
    }
    drain_timeout_ms = opts.drain_timeout_ms;
    stream_idle_timeout_ms = opts.stream_idle_timeout_ms;
    if (require_mtls && (opts.tls_cert.empty() || opts.tls_key.empty())) {
        fprintf(stderr, "--tls-ca requires --tls-cert/--tls-key\n");
        return 1;
    }

    raiseFdLimit();

    g_self = this;
    loop = hloop_new(0);
    if (loop == NULL) {
        fprintf(stderr, "hloop_new failed\n");
        return 3;
    }
    if (!opts.tls_cert.empty() && !opts.tls_key.empty()) {
        listenio = hloop_create_ssl_server(loop, host.c_str(), port, acceptCb);
        if (listenio) {
            hssl_ctx_opt_t opt;
            memset(&opt, 0, sizeof(opt));
            opt.crt_file = opts.tls_cert.c_str();
            opt.key_file = opts.tls_key.c_str();
            opt.ca_file = opts.tls_ca.empty() ? NULL : opts.tls_ca.c_str();
            opt.verify_peer = opts.tls_ca.empty() ? 0 : 1;
            opt.endpoint = HSSL_SERVER;
            if (hio_new_ssl_ctx(listenio, &opt) != 0) {
                fprintf(stderr, "ssl ctx init failed\n");
                return 3;
            }
        }
    } else {
        listenio = hloop_create_tcp_server(loop, host.c_str(), port, acceptCb);
    }
    if (listenio == NULL) {
        fprintf(stderr, "listen %s:%d failed\n", host.c_str(), port);
        return 2;
    }
    started_at_ms = hloop_now_ms(loop);
    // 每次启动重新生成，不落盘；管理面通过 adminSecret() 取走
    admin_proxy_secret = rtutil::newAdminToken();

    hsignal_t* sig;
    sig = hsignal_add(loop, shutdownCb, SIGTERM);
    hevent_set_userdata(sig, this);
    sig = hsignal_add(loop, shutdownCb, SIGINT);
    hevent_set_userdata(sig, this);
    htimer_t* sweeper = htimer_add(loop, [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->sweepPending(); }, 1000, INFINITE);
    hevent_set_userdata(sweeper, this);
    // 已建流的空闲回收：客户端异常挂住时不至于白占 token 会话配额
    htimer_t* ssweeper = htimer_add(loop, [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->sweepStreams(); }, 5000, INFINITE);
    hevent_set_userdata(ssweeper, this);
    // agent 控制连接空闲巡检：整机失联时不能一直显示在线
    htimer_t* asweeper = htimer_add(loop, [](htimer_t* t) { ((RelayServer*)hevent_userdata(t))->sweepIdleAgents(); }, 5000, INFINITE);
    hevent_set_userdata(asweeper, this);
    htimer_t* t = htimer_add(loop, statsCb, 60000, INFINITE);
    hevent_set_userdata(t, this);
    // 过期 / 配额的兜底扫描（限流与计量本身在收发路径上实时完成）
    htimer_t* tk = htimer_add(loop, tokenCb, 5000, INFINITE);
    hevent_set_userdata(tk, this);
    // 离线 sysinfo 快照清理：30s 一轮，淘汰过期与超量条目
    htimer_t* mt = htimer_add(loop, [](htimer_t* t2) {
        ((RelayServer*)hevent_userdata(t2))->pruneSysinfoLast();
    }, 30000, INFINITE);
    hevent_set_userdata(mt, this);
    // 带宽整形恢复：50ms 粒度，只有被暂停的连接才会被遍历到
    htimer_t* rt = htimer_add(loop,
                              [](htimer_t* t2) { ((RelayServer*)hevent_userdata(t2))->rateSweep(); }, 50,
                              INFINITE);
    hevent_set_userdata(rt, this);

    logf_("[relay] listening on %s:%d (%s, acl=%s)", host.c_str(), port,
          (!opts.tls_cert.empty() && !opts.tls_key.empty()) ? "tls" : "tcp",
          allow_all ? "allow-all" : "permission-groups");
    if (!require_mtls) {
        logf_w_("[relay] no peer identity verification (--tls-ca off); "
                "peers can claim any devid/user");
    }
    return 0;
}

bool RelayServer::postToLoop(std::function<void()> fn) {
    if (loop == NULL) return false;
    auto* boxed = new std::function<void()>(std::move(fn));
    hevent_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.event_type = (hevent_type_e)(HEVENT_TYPE_CUSTOM + 1);
    ev.cb = [](hevent_t* e) {
        auto* f = (std::function<void()>*)e->userdata;
        (*f)();
        delete f;
    };
    ev.userdata = boxed;
    hloop_post_event(loop, &ev);
    return true;
}

uint64_t RelayServer::nowMs() {
    return loop ? hloop_now_ms(loop) : 0;
}

void RelayServer::runLoop() {
    if (loop) hloop_run(loop);
}

void RelayServer::releaseLoop() {
    hloop_free(&loop);
}

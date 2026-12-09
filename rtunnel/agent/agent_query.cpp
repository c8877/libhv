// 指标、网络、进程、预热：relay 的查询帧与本地页轮询共用同一套采集。
#include "agent_app.hpp"
#include "agent_util.hpp"
#include "agent_plugin_api.hpp"
#include "common/gzip_util.hpp"
#include "common/stream_util.hpp"
#include "common/sha256.hpp"
#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/logging.hpp"
#include "common/shell_spawn.hpp"
#include "fs_session.hpp"
#include "net_service.hpp"
#include "proc_service.hpp"
#include "sysop_service.hpp"
#include "storage_service.hpp"
#include "exec_service.hpp"
#include "../common/net_scan.hpp"
#include "../common/nmap_run.hpp"
#include "../common/device_fp.hpp"
#include "../common/token_util.hpp"
#include "ota_pkg.hpp"
#include "ota_internal.hpp"
#ifdef RTUNNEL_AGENT_WEB
#include "agent_web.hpp"
#endif
#include "agent_post.hpp"

#include <stdio.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/sysinfo.h>
#include <sys/reboot.h>
#include <shadow.h>
#include <crypt.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <string.h>
#include <unistd.h>
#include <fstream>
#include <chrono>
#include <pthread.h>
#include <set>
#include <sstream>
#include <thread>
#include <vector>
#if defined(WITH_OPENSSL)
#include "openssl/evp.h"
#include "openssl/x509.h"
#include "openssl/pem.h"
#include "openssl/bio.h"
#endif

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <pty.h>

// 指标点查询：relay 的 METRICS_QUERY 与本地页 /api/v1/metrics 共用。
// ring 在 loop 线程写、HTTP 线程读，用 series_mu_ 保护。
std::string AgentApp::metricPointsJson(const nlohmann::json& q) {
    using nlohmann::json;
    std::string name = q.value("series", "");
    long long since = q.value("since_ts", (long long)0);
    long long oldest = 0, newest = 0;
    json pts = json::array();
    bool truncated = false;
    {
        std::lock_guard<std::mutex> lk(series_mu_);
        auto it = series_rings.find(name);
        if (it != series_rings.end()) {
            for (auto& line : it->second) {
                auto p = json::parse(line, nullptr, false);
                if (p.is_discarded()) continue;
                long long ts = p.value("ts", (long long)0);
                if (!oldest) oldest = ts;
                newest = ts;
                if (since > 0 && ts <= since) continue;
                if (since > 0 && oldest > since && ts == oldest) truncated = true;
                pts.push_back(p);
            }
        }
    }
    json out;
    out["series"] = name;
    out["oldest_ts"] = oldest;
    out["newest_ts"] = newest;
    out["truncated"] = truncated;
    out["points"] = std::move(pts);
    return out.dump();
}

// 同步采集一帧网络快照。relay 的 NET_REQ 与本地页 /api/v1/net 共用，
// 会 fork lsipc，调用方必须放在工作线程。
std::string AgentApp::netSnapshotJson(const nlohmann::json& rj) {
    using nlohmann::json;
    rtnet::Options opt;
    opt.scope = rj.value("scope", std::string("all"));
    if (!rtnet::scopeValid(opt.scope)) opt.scope = "all";
    opt.with_proc = rj.value("proc", true);
    opt.page = rj.value("page", 1);
    opt.page_size = rj.value("page_size", 10);
    opt.q = rj.value("q", std::string());
    opt.sort = rj.value("sort", std::string());
    opt.dir = rj.value("dir", 0);
    opt.listen_only = rj.value("listen", false);
    opt.utype = rj.value("utype", std::string("all"));
    opt.ipc_kind = rj.value("ipc_kind", std::string("shm"));
    bool refresh = rj.value("refresh", false);
    bool want_ipc = (opt.scope == "ipc" || opt.scope == "all");

    // IPC 采集要 fork 三次，30s 内复用上次结果；tcp/udp/unix 每次都实时读
    json cached;
    bool fresh = false;
    if (want_ipc && !refresh) {
        std::lock_guard<std::mutex> lk(net_mu_);
        if (!net_ipc_cache_.is_null() && wallMs() - net_ipc_ts_ < 30000) {
            cached = net_ipc_cache_;
            fresh = true;
        }
    }
    opt.with_ipc = want_ipc && !fresh;

    std::string err;
    json out = rtnet::collect(opt, err);
    if (!err.empty()) out["error"] = err;
    if (out.contains("ipc")) {
        json full = out["ipc"];
        {
            std::lock_guard<std::mutex> lk(net_mu_);
            net_ipc_cache_ = full;
            net_ipc_ts_ = wallMs();
        }
        out["ipc"] = rtnet::pageIpc(full, opt);
    }
    else if (fresh) {
        out["ipc"] = rtnet::pageIpc(cached, opt);
        if (out.contains("summary")) out["summary"]["ipc"] = cached.value("total", 0);
    }
    return out.dump();
}

void AgentApp::handleNetReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    std::string req;
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        req = r.strBytes();
    }
    json rj = json::parse(req, nullptr, false);
    if (rj.is_discarded() || !rj.is_object()) rj = json::object();

    // 采集要扫 /proc 与 fork lsipc，交给查询 worker 串行执行；队列满时直接拒绝
    if (!querySubmit([this, sid, rj]() {
            postFrame(this, loop, rtnp::NET_INFO, sid, netSnapshotJson(rj));
        })) {
        json e;
        e["error"] = "busy";
        e["scope"] = rj.value("scope", std::string("all"));
        e["summary"] = {{"tcp", -1}, {"udp", -1}, {"unix", -1}, {"ipc", -1}};
        sendJsonFrame(io, rtnp::NET_INFO, sid, e);
    }
}

// 同步取一页进程列表。relay 的 PROC_REQ 与本地页 /api/v1/procs 共用，
// 缓存未命中时要双采样 300ms，调用方必须放在工作线程。
std::string AgentApp::procsListJson(const nlohmann::json& rj) {
    using nlohmann::json;
    rtproc::Options opt;
    opt.sort = rj.value("sort", std::string("cpu"));
    opt.dir = rj.value("dir", 0);
    opt.q = rj.value("q", std::string());
    opt.kernel = rj.value("kernel", false);
    opt.page = rj.value("page", 1);
    opt.page_size = rj.value("page_size", 10);
    bool force = rj.value("refresh", false); // 自动刷新/手动刷新要求重新采样

    // 预热缓存命中：用已有采样渲染，省掉 300ms 双采样
    uint64_t now_ms = wallMs();
    if (!force) {
        rtproc::Snapshot snap;
        bool hit = false;
        {
            std::lock_guard<std::mutex> lk(proc_cache_mu_);
            if (proc_cache_.ts && now_ms >= proc_cache_.ts && now_ms - proc_cache_.ts <= 35000) {
                snap = proc_cache_;
                hit = true;
            }
        }
        if (hit) {
            json out = rtproc::render(snap, opt, now_ms - snap.ts);
            out["op"] = "list";
            return out.dump();
        }
    }

    // 有 1s 以上的旧快照时，用两次快照的间隔算 CPU%，只采一次 /proc，
    // 既不把本次扫描开销当成 agent 的高 CPU，也省掉 300ms 等待。
    rtproc::Snapshot prev;
    bool diff = false;
    {
        std::lock_guard<std::mutex> lk(proc_cache_mu_);
        if (proc_cache_.ts && now_ms > proc_cache_.ts &&
            now_ms - proc_cache_.ts >= 1000 && now_ms - proc_cache_.ts <= 35000) {
            prev = proc_cache_;
            diff = true;
        }
    }

    rtproc::Snapshot snap;
    std::string err;
    json out;
    bool ok = diff ? rtproc::sample(snap, err, 0) : rtproc::sample(snap, err);
    if (ok) {
        if (diff) rtproc::diffCpu(snap, prev);
        out = rtproc::render(snap, opt, 0);
        {
            std::lock_guard<std::mutex> lk(proc_cache_mu_);
            proc_cache_ = std::move(snap);
        }
        warm_next_ms_.store(wallMs() + 30000);
    }
    else {
        out = json::object();
        out["error"] = err;
    }
    out["op"] = "list";
    return out.dump();
}

void AgentApp::handleProcReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    std::string req;
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        req = r.strBytes();
    }
    json rj = json::parse(req, nullptr, false);
    if (rj.is_discarded() || !rj.is_object()) rj = json::object();
    std::string op = rj.value("op", std::string("list"));

    // 信号与详情很快，直接在 loop 里做；列表要两次采样，放后台线程
    if (op == "signal") {
        int pid = rj.value("pid", 0);
        int sig = rj.value("signal", SIGTERM);
        json out;
        out["op"] = "signal";
        out["pid"] = pid;
        out["signal"] = sig;
        if (geteuid() != 0) {
            // 非 root 只能杀自己的进程：别人的进程交给 helper（root）发信号。
            json params;
            params["pid"] = pid;
            params["signal"] = sig;
            json r = rtsysop::run("proc_signal", params);
            bool ok = r.is_object() && r.value("ok", false);
            out["ok"] = ok;
            if (!ok) out["error"] = r.is_object() ? r.value("error", std::string("发送信号失败"))
                                                  : std::string("root 辅助进程不可用");
        }
        else {
            std::string err;
            bool ok = rtproc::sendSignal(pid, sig, err);
            out["ok"] = ok;
            if (!ok) out["error"] = err;
        }
        sendJsonFrame(io, rtnp::PROC_INFO, sid, out);
        return;
    }

    if (op == "detail") {
        int pid = rj.value("pid", 0);
        std::string err;
        json out = rtproc::detail(pid, err);
        out["op"] = "detail";
        if (!err.empty()) out["error"] = err;
        sendJsonFrame(io, rtnp::PROC_INFO, sid, out);
        return;
    }

    if (!querySubmit([this, sid, rj]() {
            postFrame(this, loop, rtnp::PROC_INFO, sid, procsListJson(rj));
        })) {
        json e;
        e["op"] = "list";
        e["error"] = "busy";
        sendJsonFrame(io, rtnp::PROC_INFO, sid, e);
    }
}

void AgentApp::handleSysopReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    std::string req;
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        req = r.strBytes();
    }
    json rj = json::parse(req, nullptr, false);
    if (rj.is_discarded() || !rj.is_object()) rj = json::object();
    std::string op = rj.value("op", std::string());
    json params = json::object();
    if (rj.contains("params") && rj["params"].is_object()) params = rj["params"];

    // strace/ping 会阻塞到超时，必须放查询线程；结果裁到帧上限以内
    std::vector<std::string> roots;
    roots.push_back(file_dir);
    roots.push_back("/tmp");
    if (!querySubmit([this, sid, op, params, roots]() {
            json out = rtplugapi::isPluginOp(op) ? rtplugapi::handle(op, params, roots, false)
                                                 : rtsysop::run(op, params);
            std::string body = out.dump();
            if (body.size() > 30000) {
                json e;
                e["ok"] = false;
                e["op"] = op;
                e["error"] = "结果过大，请缩小查询范围";
                body = e.dump();
            }
            postFrame(this, loop, rtnp::SYSOP_INFO, sid, body);
        })) {
        json e;
        e["ok"] = false;
        e["op"] = op;
        e["error"] = "busy";
        sendJsonFrame(io, rtnp::SYSOP_INFO, sid, e);
    }
}

void AgentApp::ensureWarmTimer() {
    if (warm_timer_started_) return;
    warm_timer_started_ = true;
    htimer_t* t = htimer_add(loop, warmTickCb, 5000, INFINITE);
    hevent_set_userdata(t, this);
}

void AgentApp::warmTickCb(htimer_t* t) {
    ((AgentApp*)hevent_userdata(t))->onWarmTick();
}

// 页面打开期间每 30s 预采样一次进程列表，结果进缓存。
// 服务列表和存储扫描只在页面实际请求时做，不做定时刷新。
void AgentApp::onWarmTick() {
    uint64_t now = wallMs();
    uint64_t until = warm_until_ms_.load(std::memory_order_relaxed);
    if (!until || now > until) return;
    if (now < warm_next_ms_.load(std::memory_order_relaxed)) return;
    int expect = 0;
    if (!warm_inflight_.compare_exchange_strong(expect, 1)) return;
    warm_next_ms_.store(now + 30000);

    // 进程采样排到查询 worker，和 relay/本地页的请求共用同一个串行队列。
    if (!querySubmit([this]() {
            rtproc::Snapshot snap;
            std::string err;
            if (rtproc::sample(snap, err)) {
                std::lock_guard<std::mutex> lk(proc_cache_mu_);
                proc_cache_ = std::move(snap);
            }
            warm_inflight_.store(0);
        })) {
        warm_inflight_.store(0);
    }
}

namespace {
struct WarmKick {
    hevent_t ev;
    AgentApp* app = nullptr;
};
} // namespace

#ifdef RTUNNEL_AGENT_WEB
// 本地页打开/轮询时续期预热。可从 HTTP 工作线程调用：
// 续期是原子写，预热与 timer 初始化投递回 loop 线程。
void AgentApp::requestWarm(uint64_t ttl_ms) {
    uint64_t now = wallMs();
    uint64_t until = now + ttl_ms;
    uint64_t old = warm_until_ms_.load(std::memory_order_relaxed);
    while (old < until &&
           !warm_until_ms_.compare_exchange_weak(old, until, std::memory_order_relaxed)) {
    }
    if (!loop || now < warm_next_ms_.load(std::memory_order_relaxed)) return;
    WarmKick* k = new WarmKick;
    memset(&k->ev, 0, sizeof k->ev);
    k->ev.cb = warmKickCb;
    k->ev.userdata = k;
    k->app = this;
    hloop_post_event(loop, &k->ev);
}

void AgentApp::warmKickCb(hevent_t* ev) {
    WarmKick* k = static_cast<WarmKick*>(hevent_userdata(ev));
    AgentApp* app = k->app;
    delete k;
    if (!app) return;
    app->ensureWarmTimer();
    app->onWarmTick();
}
#endif



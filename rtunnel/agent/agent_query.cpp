// 指标、网络、进程、预热：relay 的查询帧与本地页轮询共用同一套采集。
#include "agent_app.hpp"
#include "agent_util.hpp"
#include "agent_plugin_api.hpp"
#include "sysinfo_bridge.hpp"
#include "common/gzip_util.hpp"
#include "common/stream_util.hpp"
#include "common/sha256.hpp"
#include "hversion.h"
#include "cpputil/json.hpp"
#include "common/logging.hpp"
#include "common/shell_spawn.hpp"
#include "fs_session.hpp"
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

// 同步采集一帧网络快照。relay 的 NET_REQ 与本地页 /api/v1/net 共用；
// 采集与 IPC 缓存都在 sysinfo-net 插件里，调用方必须放在工作线程。
std::string AgentApp::netSnapshotJson(const nlohmann::json& rj) {
    return rtinfo::netSnapshotJson(rj);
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

// 同步取一页进程列表。采样、缓存与预热都在 sysinfo-proc 插件里；
// 这里只把「刚刷新过」记下来，供 30s 预热调度跳过最近一次。
std::string AgentApp::procsListJson(const nlohmann::json& rj) {
    std::string body = rtinfo::procsListJson(rj);
    nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_object() && !j.contains("error")) warm_next_ms_.store(wallMs() + 30000);
    return body;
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
        // 统一走系统运维：sysop-proc 在非 root 时会经 root helper 提权，
        // root 运行时直接 kill，核心不再自己判断身份。
        json params;
        params["pid"] = pid;
        params["signal"] = sig;
        json r = rtsysop::run("proc_signal", params);
        bool ok = r.is_object() && r.value("ok", false);
        out["ok"] = ok;
        if (!ok) out["error"] = r.is_object() ? r.value("error", std::string("发送信号失败"))
                                              : std::string("root 辅助进程不可用");
        sendJsonFrame(io, rtnp::PROC_INFO, sid, out);
        return;
    }

    if (op == "detail") {
        int pid = rj.value("pid", 0);
        // sendJsonFrame 收的是 json：桥返回的是字符串，直接传会被再编一层引号
        json d = json::parse(rtinfo::procDetailJson(pid), nullptr, false);
        if (!d.is_object()) d = json{{"op", "detail"}, {"pid", pid}, {"error", "详情解析失败"}};
        sendJsonFrame(io, rtnp::PROC_INFO, sid, d);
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
            // 单帧 payload 32KB。插件界面（lan-nmap 有七个场景）和诊断输出会超过它，
            // 先 gzip 一次：首字节 0x01 表示「后面是 gzip」，relay 收到后解开。
            // JSON 一定以 '{' 开头，不会和这个标记撞上。
            if (body.size() > 24000) {
                std::string gz;
                if (gzipCompress(body, gz) && gz.size() + 1 < body.size()) {
                    body.assign(1, '\x01');
                    body += gz;
                }
            }
            if (body.size() > 32000) {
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

    // 预热也排到查询 worker，和 relay/本地页的请求共用同一个串行队列；
    // 采样与缓存由 sysinfo-proc 插件负责。
    if (!querySubmit([this]() {
            rtinfo::warmProcs();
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



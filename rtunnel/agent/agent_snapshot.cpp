// 本地页数据：定时快照、按需刷新、SYSINFO 全量帧。
#include "agent_app.hpp"
#include "agent_util.hpp"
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

namespace {

struct WebKick {
    hevent_t ev;
    AgentApp* app = nullptr;
};

} // namespace

#ifdef RTUNNEL_AGENT_WEB
void AgentApp::refreshWebSnapshot() {
    uint64_t now = wallMs();
    // 无人看页面时降到 10s：mounts 的 statvfs 与 /proc 读取没必要每 2s 跑一遍；
    // 页面请求会通过 noteWebRequest 立即补齐一次，再恢复 2s 节奏。
    bool active = web_req_ms_.load(std::memory_order_relaxed) + 15000 > now;
    if (!active && web_snapshot_ms_.load(std::memory_order_relaxed) + 10000 > now) return;
    nlohmann::json j = buildSysinfo();
    // 本地页 HTTP 快照不能把令牌本身发给任何本机访问者（令牌只经 relay 下发给管理端）
    if (j["caps"].is_object()) j["caps"].erase("web_token");
    j["ok"] = true;
    j["ts"] = (long long)time(NULL) * 1000;
    j["web"] = {{"listen", web_listen}, {"interval_ms", 2000}};
    std::string body = j.dump();
    {
        std::lock_guard<std::mutex> lk(web_mu_);
        web_body_.swap(body);
    }
    web_snapshot_ms_.store(now, std::memory_order_relaxed);
}

// HTTP 线程调用：记录活跃时间，快照不新鲜时投递一次重建，首屏不用等定时器。
void AgentApp::noteWebRequest() {
    uint64_t now = wallMs();
    web_req_ms_.store(now, std::memory_order_relaxed);
    if (web_snapshot_ms_.load(std::memory_order_relaxed) + 1500 > now) return;
    if (!loop) return;
    if (web_kick_pending_.exchange(1) != 0) return;
    WebKick* k = new WebKick;
    memset(&k->ev, 0, sizeof k->ev);
    k->ev.cb = webKickCb;
    k->ev.userdata = k;
    k->app = this;
    hloop_post_event(loop, &k->ev);
}

void AgentApp::webKickCb(hevent_t* ev) {
    WebKick* k = static_cast<WebKick*>(hevent_userdata(ev));
    AgentApp* app = k->app;
    delete k;
    if (!app) return;
    app->web_kick_pending_.store(0, std::memory_order_relaxed);
    app->refreshWebSnapshot();
}

#endif

std::string AgentApp::webSnapshot() {
    std::lock_guard<std::mutex> lk(web_mu_);
    if (web_body_.empty()) return "{\"ok\":false,\"error\":\"snapshot not ready\"}";
    return web_body_;
}

void AgentApp::sendSysinfo(int mode) {
    using nlohmann::json;
    json j = buildSysinfo();

    nlohmann::json sig;
    for (const char* k : {"version", "helper_id", "helper_ok", "machine", "kernel", "cpu_model", "cpu_count", "board", "mem_total_kb", "swap_total_kb", "caps", "mtls", "cert_serial"}) {
        if (j.contains(k)) sig[k] = j[k];
    }
    sig["mounts"] = nlohmann::json::array();
    for (auto& m : j["mounts"]) sig["mounts"].push_back({{"mount", m["mount"]}, {"fstype", m["fstype"]}, {"total_kb", m["total_kb"]}});
    sig["nics"] = nlohmann::json::array();
    for (auto& n : j["nics"]) sig["nics"].push_back(n["name"]);
    std::string sigs = sig.dump();

    nlohmann::json out;
    if (mode == 1 && !sysinfo_sig.empty() && sigs == sysinfo_sig) {
        out["full"] = false;
        out["helper_ok"] = j["helper_ok"];
        out["swap_free_kb"] = j["swap_free_kb"];
        // 概览页要实时 CPU/负载/内存，不能只在全量帧里带
        out["cpu_usage"] = j["cpu_usage"];
        out["cpu_cores"] = j["cpu_cores"];
        if (j.contains("loadavg")) out["loadavg"] = j["loadavg"];
        out["mem_free_kb"] = j["mem_free_kb"];
        out["mem_available_kb"] = j["mem_available_kb"];
        out["mounts"] = nlohmann::json::array();
        for (auto& m : j["mounts"]) out["mounts"].push_back({{"mount", m["mount"]}, {"used_kb", m["used_kb"]}, {"avail_kb", m["avail_kb"]}});
        out["nics"] = nlohmann::json::array();
        // 增量帧带上网卡全部字段：IP/状态会变，收发计数每次都在增长
        for (auto& n : j["nics"]) out["nics"].push_back(n);
        out["serial"] = j["serial"];
    }
    else {
        sysinfo_sig = sigs;
        j["full"] = true;
        out = j;
    }
    std::string body = out.dump();
    if (out.value("full", false)) {
        // 诊断包要带走一份 sysinfo；lite（无本地页）没有定时快照，用最近一次全量帧补上。
        std::lock_guard<std::mutex> lk(web_mu_);
        web_body_ = body;
        web_snapshot_ms_.store(wallMs(), std::memory_order_relaxed);
    }
    rtnp::Writer w;
    w.str(body.c_str());
    rtnp::send(io, rtnp::SYSINFO, 0, w.data, (uint16_t)w.len);
}

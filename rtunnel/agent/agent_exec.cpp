// 受控执行、网段扫描、nmap 与预热续期：都在 worker 线程跑，结果投递回 loop。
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

// B→C：受控命令执行。只接受 argv 数组，不经过 shell；必须命中 --allow-exec 白名单。
void AgentApp::handleExecReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    json rj = json::object();
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        std::string req = r.strBytes();
        auto j = json::parse(req, nullptr, false);
        if (!j.is_discarded() && j.is_object()) rj = j;
    }
    auto fail = [this, sid](const std::string& err) {
        json e;
        e["ok"] = false;
        e["error"] = err;
        sendJsonFrame(io, rtnp::EXEC_END, sid, e);
    };

    rtexec::Options opt;
    opt.allow = rtexec::parseAllow(allow_exec);
    opt.max_timeout_ms = exec_timeout_ms;
    opt.max_bytes = exec_max_bytes;
    if (opt.allow.empty()) {
        fail("命令执行未启用（启动参数缺少 --allow-exec）");
        return;
    }
    if (rj.contains("shell") && rj["shell"].is_boolean() && rj["shell"].get<bool>()) {
        fail("不支持 shell 模式，请传 argv 数组");
        return;
    }
    std::vector<std::string> argv;
    if (rj.contains("argv") && rj["argv"].is_array()) {
        for (auto& v : rj["argv"]) {
            if (!v.is_string()) {
                fail("argv 必须是字符串数组");
                return;
            }
            argv.push_back(v.get<std::string>());
        }
    }
    if (argv.empty()) {
        fail("argv 为空");
        return;
    }
    std::string reason;
    if (!rtexec::allowed(opt, argv, reason)) {
        fail(reason);
        return;
    }
    if (exec_active >= 2) {
        fail("busy: 同时执行的命令过多");
        return;
    }

    int timeout_ms = rj.value("timeout_ms", exec_timeout_ms);
    size_t max_bytes = (size_t)rj.value("max_bytes", (long long)exec_max_bytes);
    std::string cwd = rj.value("cwd", std::string());
    exec_active++;
    bool submitted = execSubmit([this, sid, argv, cwd, timeout_ms, max_bytes, opt]() {
        rtexec::Result r;
        rtexec::run(opt, argv, cwd, timeout_ms, max_bytes, r);

        ExecPost* p = new ExecPost;
        memset(&p->ev, 0, sizeof p->ev);
        p->ev.cb = execPostCb;
        p->ev.userdata = p;
        p->app = this;
        p->sid = sid;
        const size_t kChunk = rtnp::MAX_PAYLOAD - 5;   // 1 字节流标记 + 4 字节长度
        auto addChunks = [&](char tag, const std::string& s) {
            for (size_t off = 0; off < s.size(); off += kChunk) {
                size_t n = s.size() - off;
                if (n > kChunk) n = kChunk;
                std::string c;
                c.reserve(n + 5);
                c.push_back(tag);
                // 长度用大端 4 字节：relay 原样拼接，管理面按此切分
                c.push_back((char)((n >> 24) & 0xff));
                c.push_back((char)((n >> 16) & 0xff));
                c.push_back((char)((n >> 8) & 0xff));
                c.push_back((char)(n & 0xff));
                c.append(s, off, n);
                p->chunks.push_back(std::move(c));
            }
        };
        addChunks(0, r.out);
        addChunks(1, r.err);

        json end;
        end["ok"] = r.ok;
        end["exit_code"] = r.exit_code;
        end["signal"] = r.signal;
        end["duration_ms"] = r.duration_ms;
        end["stdout_bytes"] = (long long)r.stdout_bytes;
        end["stderr_bytes"] = (long long)r.stderr_bytes;
        end["truncated"] = r.truncated;
        end["timed_out"] = r.timed_out;
        if (!r.error.empty()) end["error"] = r.error;
        p->end = end.dump();
        hloop_post_event(loop, &p->ev);
    });
    if (!submitted) {
        exec_active--;
        fail("busy: 命令队列已满");
    }
}

// B→C：局域网扫描。只允许私网网段、单端口、最多 1024 个地址，
// 交给查询线程执行，避免占住事件循环；没有 nmap 时退回内置 TCP 扫描。
void AgentApp::handleScanReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    json rj = json::object();
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        auto j = json::parse(r.strBytes(), nullptr, false);
        if (!j.is_discarded() && j.is_object()) rj = j;
    }
    std::string cidr = rj.value("cidr", std::string());
    int port = rj.value("port", 22);
    int timeout_ms = rj.value("timeout_ms", 600);
    std::string engine = rj.value("engine", std::string("auto"));
    if (engine != "nmap" && engine != "tcp") engine = "auto";
    if (port < 1 || port > 65535) port = 22;
    if (timeout_ms < 100) timeout_ms = 100;
    if (timeout_ms > 2000) timeout_ms = 2000;

    if (!querySubmit([this, sid, cidr, port, timeout_ms, engine]() {
            std::string target = cidr.empty() ? netScanLocalCidr() : cidr;
            NetScanResult r;
            if (target.empty()) {
                r.error = "设备没有可用的私有 IPv4 地址，请手动填网段";
            }
            else {
                r = netScanSubnet(target, port, timeout_ms, engine);
            }
            json o;
            o["ok"] = r.ok;
            o["cidr"] = target;
            o["port"] = port;
            o["engine"] = r.engine;
            o["scanned"] = r.scanned;
            o["duration_ms"] = r.duration_ms;
            if (!r.error.empty()) o["error"] = r.error;
            json items = json::array();
            for (auto& h : r.items) {
                json it;
                it["host"] = h.host;
                it["port"] = h.port;
                it["service"] = h.service;
                it["rtt_ms"] = h.rtt_ms;
                items.push_back(it);
            }
            o["items"] = items;
            postFrame(this, loop, rtnp::SCAN_INFO, sid, o.dump());
        })) {
        json e;
        e["ok"] = false;
        e["error"] = "busy: 扫描队列已满";
        e["cidr"] = cidr;
        e["items"] = json::array();
        sendJsonFrame(io, rtnp::SCAN_INFO, sid, e);
    }
}

// nmap 结果可能几百 KB，单帧放不下：u16 part + u16 total + str chunk。
// 从工作线程投递，顺序由 hloop 的事件队列保证。
static void postNmapJson(AgentApp* app, hloop_t* lp, uint32_t sid, const std::string& body) {
    const size_t kChunk = 24 * 1024;
    size_t total = body.empty() ? 1 : (body.size() + kChunk - 1) / kChunk;
    if (total > 60000) total = 60000;   // 兜底，正常不会接近
    for (size_t i = 0; i < total; ++i) {
        size_t off = i * kChunk;
        size_t n = std::min(kChunk, body.size() > off ? body.size() - off : (size_t)0);
        rtnp::Writer w;
        w.u16((uint16_t)i);
        w.u16((uint16_t)total);
        w.strn(body.data() + off, n);
        postRawFrame(app, lp, rtnp::NMAP_INFO, sid, std::string((const char*)w.data, w.len));
    }
}

// B→C：场景化 nmap。参数在 common/nmap_run 里校验并拼 argv，不经过 shell；
// 目标只允许私有 IPv4 网段，最多 1024 个地址。
void AgentApp::handleNmapReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint32_t sid = f->sid;
    json rj = json::object();
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        auto j = json::parse(r.strBytes(), nullptr, false);
        if (!j.is_discarded() && j.is_object()) rj = j;
    }

    NmapOptions opt;
    opt.target = rj.value("target", std::string());
    opt.profile = rj.value("profile", std::string("ports"));
    opt.timing = rj.value("timing", 4);
    opt.skip_ping = rj.value("skip_ping", true);
    opt.no_dns = rj.value("no_dns", true);
    opt.open_only = rj.value("open_only", true);
    opt.reason = rj.value("reason", true);
    opt.traceroute = rj.value("traceroute", false);
    opt.os_guess = rj.value("os_guess", false);
    opt.max_retries = rj.value("max_retries", 2);
    opt.host_timeout_s = rj.value("host_timeout_s", 0);
    opt.discovery_method = rj.value("discovery_method", std::string("default"));
    opt.scan_type = rj.value("scan_type", std::string("connect"));
    opt.port_mode = rj.value("port_mode", std::string("top"));
    opt.top_ports = rj.value("top_ports", 1000);
    opt.port_list = rj.value("port_list", std::string());
    opt.version = rj.value("version", false);
    opt.version_intensity = rj.value("version_intensity", 7);
    opt.os_scan = rj.value("os_scan", false);
    opt.script_args = rj.value("script_args", std::string());
    opt.exclude = rj.value("exclude", std::string());
    opt.min_rate = rj.value("min_rate", 0);
    opt.max_rate = rj.value("max_rate", 0);
    opt.timeout_s = rj.value("timeout_s", 0);
    if (rj.contains("script_groups") && rj["script_groups"].is_array()) {
        for (auto& x : rj["script_groups"]) {
            if (x.is_string()) opt.script_groups.push_back(x.get<std::string>());
        }
    }
    if (rj.contains("script_names") && rj["script_names"].is_array()) {
        for (auto& x : rj["script_names"]) {
            if (x.is_string()) opt.script_names.push_back(x.get<std::string>());
        }
    }

    auto sendErr = [this, sid](const std::string& msg) {
        nlohmann::json e;
        e["ok"] = false;
        e["error"] = msg;
        e["hosts"] = nlohmann::json::array();
        postNmapJson(this, loop, sid, e.dump());
    };

    std::string err;
    if (!nmapValidate(opt, err)) {
        sendErr(err);
        return;
    }
    std::string ver;
    if (!nmapAvailable(ver)) {
        sendErr("设备上没有可用的 nmap（/usr/bin/nmap）。装好 nmap 后再用这个面板，"
                "或回到「接入新主机」用内置 TCP 扫描找 SSH。");
        return;
    }
    if (!nmapSubmit([this, sid, opt]() {
            NmapRunResult r = nmapRun(opt, &nmap_stop_);
            nlohmann::json o;
            o["ok"] = r.ok;
            if (!r.error.empty()) o["error"] = r.error;
            o["version"] = r.version;
            o["command"] = r.command;
            o["duration_ms"] = r.duration_ms;
            o["scanned"] = r.scanned;
            o["hosts_up"] = r.hosts_up;
            o["truncated"] = r.truncated;
            o["target"] = opt.target;
            o["profile"] = opt.profile;
            const size_t kTextMax = 120 * 1024;
            if (r.text.size() > kTextMax) {
                o["text"] = r.text.substr(0, kTextMax);
                o["truncated"] = true;
            }
            else {
                o["text"] = r.text;
            }
            nlohmann::json hs = nlohmann::json::array();
            for (auto& h : r.hosts) {
                nlohmann::json one;
                one["host"] = h.host;
                one["name"] = h.name;
                one["state"] = h.state;
                one["os"] = h.os;
                nlohmann::json ps = nlohmann::json::array();
                for (auto& p : h.ports) {
                    nlohmann::json pp;
                    pp["port"] = p.port;
                    pp["proto"] = p.proto;
                    pp["state"] = p.state;
                    pp["service"] = p.service;
                    pp["version"] = p.version;
                    ps.push_back(pp);
                }
                one["ports"] = ps;
                hs.push_back(one);
            }
            o["hosts"] = hs;
            postNmapJson(this, loop, sid, o.dump());
        })) {
        sendErr("busy: 已经有 nmap 在跑，等它结束再试");
    }
}

// B→C：设备详情页打开后按 ttl 续期预热（默认 120s，每 30s 采样一次）。
void AgentApp::handleWarmReq(const rtnp::Frame* f) {
    using nlohmann::json;
    uint64_t ttl = 120000;
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        std::string req = r.strBytes();
        json j = json::parse(req, nullptr, false);
        if (!j.is_discarded() && j.is_object()) {
            long long t = j.value("ttl_ms", 120000LL);
            if (t >= 30000 && t <= 600000) ttl = (uint64_t)t;
        }
    }
    uint64_t now = wallMs();
    uint64_t old = warm_until_ms_.exchange(now + ttl);
    ensureWarmTimer();
    if (!old || now > old) {
        // 首次或已过期：立即预热一轮，页面随后进来的请求就能命中
        warm_next_ms_.store(now);
        onWarmTick();
    }
}

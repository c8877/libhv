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
#include "exec_service.hpp"
#include "../common/device_fp.hpp"
#include "../common/token_util.hpp"
#include "ota_pkg.hpp"
#include "ota_internal.hpp"
#ifdef RTUNNEL_AGENT_WEB
#include "agent_web.hpp"
#endif
#include "agent_post.hpp"
#include "plugin/plugin_manager.hpp"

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

// B→C：页面有插件订阅时续租，agent 在租约期内不把这些插件空闲卸载。
// 空 ids 表示给所有 enabled 插件续租；ttl_ms<=0 立即释放。
void AgentApp::handlePluginLease(const rtnp::Frame* f) {
    using nlohmann::json;
    std::vector<std::string> ids;
    long long ttl = 0;
    if (f->len) {
        rtnp::Reader r(f->payload, f->len);
        std::string req = r.strBytes();
        json j = json::parse(req, nullptr, false);
        if (!j.is_discarded() && j.is_object()) {
            ttl = j.value("ttl_ms", 0LL);
            if (j.contains("plugins") && j["plugins"].is_array()) {
                for (auto& it : j["plugins"])
                    if (it.is_string()) ids.push_back(it.get<std::string>());
            }
        }
    }
    if (ttl > 600000) ttl = 600000;
    if (ttl < 0) ttl = 0;
    rtplug::lease(ids, ttl);
}

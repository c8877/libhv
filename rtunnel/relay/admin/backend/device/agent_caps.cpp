// 设备能力配置（端口/Shell/文件/服务/OTA/电源/串口），每组一个独立权限点。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "device/agents_internal.hpp"
#include "device/device_poll.hpp"

#include "common/gzip_util.hpp"
#include "cpputil/hasync.h"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <atomic>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>

using nlohmann::json;

static std::atomic<uint32_t> g_cfg_sid{0};

// 校验 + 下发。返回 true 表示已经把「等设备回包」交给线程池，响应由池线程写；
// 返回 false 表示已经在 ctx 上回好了（错误），调用方按状态码返回。
static bool capsDispatch(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return false;
    }
    json req;
    if (!reqObj(ctx, req)) return false;
    nlohmann::json out = nlohmann::json::object();
    bool has_ports = req.contains("ports");
    bool has_shell = req.contains("shell");
    bool has_dir = req.contains("file_dir");
    bool has_fs = req.contains("fs");
    bool has_fs_root = req.contains("fs_root");
    bool has_fs_rw = req.contains("fs_rw");
    bool has_fs_max = req.contains("fs_max_mb");
    bool has_svc = req.contains("svc");
    bool has_svc_rw = req.contains("svc_rw");
    bool has_ota = req.contains("ota");
    bool has_reboot = req.contains("reboot");
    bool has_poweroff = req.contains("poweroff");
    bool has_tty = req.contains("allow_tty");
    if (!has_ports && !has_shell && !has_dir && !has_fs && !has_fs_root && !has_fs_rw && !has_fs_max &&
        !has_svc && !has_svc_rw && !has_ota && !has_reboot && !has_poweroff && !has_tty) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "nothing to update");
        return false;
    }
    // 每个字段组独立资源：能力配置 / OTA 开关 / 串口白名单
    if ((has_ports || has_shell || has_dir || has_fs || has_fs_root || has_fs_rw || has_fs_max ||
         has_svc || has_svc_rw || has_reboot || has_poweroff) &&
        !hasPermIn(d, "device.caps.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.caps.write\"}");
        return false;
    }
    if (has_ota && !hasPermIn(d, "device.ota.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.ota.write\"}");
        return false;
    }
    if (has_tty && !hasPermIn(d, "device.tty.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.tty.write\"}");
        return false;
    }
    if (has_ports) {
        if (!req["ports"].is_array() || req["ports"].size() > 32) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "ports must be array (max 32)");
            return false;
        }
        nlohmann::json arr = nlohmann::json::array();
        std::set<int> seen;
        for (auto& v : req["ports"]) {
            if (!v.is_number_integer()) {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad port");
                return false;
            }
            int p = v.get<int>();
            if (p <= 0 || p > 65535) {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "port out of range");
                return false;
            }
            if (seen.insert(p).second) arr.push_back(p);
        }
        out["ports"] = arr;
    }
    if (has_dir) {
        if (!req["file_dir"].is_string()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "file_dir must be string");
            return false;
        }
        std::string v = req["file_dir"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 200) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad file_dir");
            return false;
        }
        out["file_dir"] = v;
    }
    if (has_fs) {
        if (!req["fs"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "fs must be bool");
            return false;
        }
        out["fs"] = req["fs"].get<bool>();
    }
    if (has_fs_root) {
        if (!req["fs_root"].is_string()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "fs_root must be string");
            return false;
        }
        std::string v = req["fs_root"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 512) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad fs_root");
            return false;
        }
        out["fs_root"] = v;
    }
    if (has_fs_rw) {
        if (!req["fs_rw"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "fs_rw must be bool");
            return false;
        }
        out["fs_rw"] = req["fs_rw"].get<bool>();
    }
    if (has_fs_max) {
        if (!req["fs_max_mb"].is_number_integer()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "fs_max_mb must be integer");
            return false;
        }
        int v = req["fs_max_mb"].get<int>();
        if (v <= 0 || v > 10240) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "fs_max_mb must be 1..10240");
            return false;
        }
        out["fs_max_mb"] = v;
    }
    if (has_svc) {
        if (!req["svc"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "svc must be bool");
            return false;
        }
        out["svc"] = req["svc"].get<bool>();
    }
    if (has_svc_rw) {
        if (!req["svc_rw"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "svc_rw must be bool");
            return false;
        }
        out["svc_rw"] = req["svc_rw"].get<bool>();
    }
    if (has_ota) {
        if (!req["ota"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "ota must be bool");
            return false;
        }
        out["ota"] = req["ota"].get<bool>();
    }
    if (has_reboot) {
        if (!req["reboot"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "reboot must be bool");
            return false;
        }
        out["reboot"] = req["reboot"].get<bool>();
    }
    if (has_poweroff) {
        if (!req["poweroff"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "poweroff must be bool");
            return false;
        }
        out["poweroff"] = req["poweroff"].get<bool>();
    }
    if (has_tty) {
        if (!req["allow_tty"].is_array() || req["allow_tty"].size() > 16) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "allow_tty must be array (max 16)");
            return false;
        }
        nlohmann::json arr = nlohmann::json::array();
        size_t total = 0;
        for (auto& v : req["allow_tty"]) {
            if (!v.is_string()) {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad tty path");
                return false;
            }
            std::string p = v.get<std::string>();
            if (p.empty() || p[0] != '/' || p.size() > 200 || p.find("..") != std::string::npos) {
                apiError(ctx, HTTP_STATUS_BAD_REQUEST, "bad tty path");
                return false;
            }
            total += p.size() + 1;
            arr.push_back(p);
        }
        if (total > 500) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "allow_tty too long");
            return false;
        }
        out["allow_tty"] = arr;
    }
    if (has_shell) {
        if (!req["shell"].is_boolean()) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "shell must be bool");
            return false;
        }
        out["shell"] = req["shell"].get<bool>();
    }
    uint32_t sid = ++g_cfg_sid;
    std::string body = out.dump();
    std::string sent = callRelayVia(d, [d, &devid, sid, &body]() { return d.relay->sendConfig(devid.c_str(), sid, body) ? std::string("1") : std::string("0"); });
    if (sent != "1") {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "device offline");
        return false;
    }
    // 等设备回包最多 config_wait_ms（默认 2s）。放在 HTTP worker 里等，4 个并发就能把
    // 整个管理台卡住（--admin-threads 默认 4：登录、所有页面一起排队），所以和别的设备
    // 查询一样交给线程池；响应与审计都在池线程里写（writeAudit 只用显式参数，
    // 不依赖线程局部的 actor）。先声明一次，路由层才不会误报「写接口没写审计」。
    auditDeclareAsync();
    const std::string who = actor.username;
    hv::async([d, ctx, devid, sid, body, who]() {
        const int wait_ms = d.settings->intOf("proxy.config_wait_ms", 2000);
        std::string ack;
        device_poll::pollUntil(device_poll::kFastMs, wait_ms, [d, &devid, sid, &ack]() {
            ack = callRelayVia(d, [d, &devid, sid]() {
                return d.relay->configAck(devid.c_str(), sid, nullptr);
            });
            return !ack.empty();
        });
        if (ack.empty()) {
            // 超时不代表设备没收到：config 已经在路上，只是回包慢了。
            writeAudit(d, who, "agent.caps", devid + " (no ack) " + body);
            apiError(ctx, HTTP_STATUS_GATEWAY_TIMEOUT, "device did not respond");
            return;
        }
        auto a = nlohmann::json::parse(ack, nullptr, false);
        if (a.is_discarded() || !a.value("ok", false)) {
            writeAudit(d, who, "agent.caps", devid + " (rejected) " + body);
            apiError(ctx, HTTP_STATUS_BAD_GATEWAY, a.value("error", std::string("agent rejected")));
            return;
        }
        writeAudit(d, who, "agent.caps", devid + " " + body);
        ctx->send(ack);
    });
    return true;
}

int handleAgentCaps(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    if (capsDispatch(d, ctx, actor)) return HTTP_STATUS_NEXT;
    return (int)ctx->response->status_code;
}

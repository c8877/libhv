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

void handleAgentCaps(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    std::string devid = ctx->param("devid");
    if (!ownsDevidIn(d, devid)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    auto req = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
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
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"nothing to update\"}");
        return;
    }
    // 每个字段组独立资源：能力配置 / OTA 开关 / 串口白名单
    if ((has_ports || has_shell || has_dir || has_fs || has_fs_root || has_fs_rw || has_fs_max ||
         has_svc || has_svc_rw || has_reboot || has_poweroff) &&
        !hasPermIn(d, "device.caps.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.caps.write\"}");
        return;
    }
    if (has_ota && !hasPermIn(d, "device.ota.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.ota.write\"}");
        return;
    }
    if (has_tty && !hasPermIn(d, "device.tty.write")) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\",\"need\":\"device.tty.write\"}");
        return;
    }
    if (has_ports) {
        if (!req["ports"].is_array() || req["ports"].size() > 32) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"ports must be array (max 32)\"}");
            return;
        }
        nlohmann::json arr = nlohmann::json::array();
        std::set<int> seen;
        for (auto& v : req["ports"]) {
            if (!v.is_number_integer()) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"bad port\"}");
                return;
            }
            int p = v.get<int>();
            if (p <= 0 || p > 65535) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"port out of range\"}");
                return;
            }
            if (seen.insert(p).second) arr.push_back(p);
        }
        out["ports"] = arr;
    }
    if (has_dir) {
        if (!req["file_dir"].is_string()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"file_dir must be string\"}");
            return;
        }
        std::string v = req["file_dir"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 200) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad file_dir\"}");
            return;
        }
        out["file_dir"] = v;
    }
    if (has_fs) {
        if (!req["fs"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs must be bool\"}");
            return;
        }
        out["fs"] = req["fs"].get<bool>();
    }
    if (has_fs_root) {
        if (!req["fs_root"].is_string()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_root must be string\"}");
            return;
        }
        std::string v = req["fs_root"].get<std::string>();
        if (v.empty() || v[0] != '/' || v.find("..") != std::string::npos || v.size() > 512) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"bad fs_root\"}");
            return;
        }
        out["fs_root"] = v;
    }
    if (has_fs_rw) {
        if (!req["fs_rw"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_rw must be bool\"}");
            return;
        }
        out["fs_rw"] = req["fs_rw"].get<bool>();
    }
    if (has_fs_max) {
        if (!req["fs_max_mb"].is_number_integer()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_max_mb must be integer\"}");
            return;
        }
        int v = req["fs_max_mb"].get<int>();
        if (v <= 0 || v > 10240) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"fs_max_mb must be 1..10240\"}");
            return;
        }
        out["fs_max_mb"] = v;
    }
    if (has_svc) {
        if (!req["svc"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"svc must be bool\"}");
            return;
        }
        out["svc"] = req["svc"].get<bool>();
    }
    if (has_svc_rw) {
        if (!req["svc_rw"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"svc_rw must be bool\"}");
            return;
        }
        out["svc_rw"] = req["svc_rw"].get<bool>();
    }
    if (has_ota) {
        if (!req["ota"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"ota must be bool\"}");
            return;
        }
        out["ota"] = req["ota"].get<bool>();
    }
    if (has_reboot) {
        if (!req["reboot"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"reboot must be bool\"}");
            return;
        }
        out["reboot"] = req["reboot"].get<bool>();
    }
    if (has_poweroff) {
        if (!req["poweroff"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"poweroff must be bool\"}");
            return;
        }
        out["poweroff"] = req["poweroff"].get<bool>();
    }
    if (has_tty) {
        if (!req["allow_tty"].is_array() || req["allow_tty"].size() > 16) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"allow_tty must be array (max 16)\"}");
            return;
        }
        nlohmann::json arr = nlohmann::json::array();
        size_t total = 0;
        for (auto& v : req["allow_tty"]) {
            if (!v.is_string()) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"bad tty path\"}");
                return;
            }
            std::string p = v.get<std::string>();
            if (p.empty() || p[0] != '/' || p.size() > 200 || p.find("..") != std::string::npos) {
                ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
                ctx->send("{\"error\":\"bad tty path\"}");
                return;
            }
            total += p.size() + 1;
            arr.push_back(p);
        }
        if (total > 500) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"allow_tty too long\"}");
            return;
        }
        out["allow_tty"] = arr;
    }
    if (has_shell) {
        if (!req["shell"].is_boolean()) {
            ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
            ctx->send("{\"error\":\"shell must be bool\"}");
            return;
        }
        out["shell"] = req["shell"].get<bool>();
    }
    uint32_t sid = ++g_cfg_sid;
    std::string body = out.dump();
    std::string sent = callRelayVia(d, [d, &devid, sid, &body]() { return d.relay->sendConfig(devid.c_str(), sid, body) ? std::string("1") : std::string("0"); });
    if (sent != "1") {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"device offline\"}");
        return;
    }
    std::string ack;
    device_poll::pollUntil(device_poll::kFastMs, d.settings->intOf("proxy.config_wait_ms", 2000),
                           [d, &devid, sid, &ack]() {
                               ack = callRelayVia(d, [d, &devid, sid]() {
                                   return d.relay->configAck(devid.c_str(), sid, nullptr);
                               });
                               return !ack.empty();
                           });
    if (ack.empty()) {
        ctx->response->status_code = HTTP_STATUS_GATEWAY_TIMEOUT;
        ctx->send("{\"error\":\"device did not respond\"}");
        return;
    }
    auto a = nlohmann::json::parse(ack, nullptr, false);
    if (a.is_discarded() || !a.value("ok", false)) {
        ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
        ctx->send("{\"error\":\"" + a.value("error", std::string("agent rejected")) + "\"}");
        return;
    }
    writeAudit(d, actor.username, "agent.caps", devid + " " + body);
    ctx->send(ack);
}

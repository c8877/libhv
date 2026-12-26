// Agent 插件 provider：经设备端 agent 插件（如 coding-agent）执行编程 CLI。
// 运行在后台线程：请求身份来自 AiProfile 里的快照，所有权限/设备归属都用快照判断。
#include "ai/ai_internal.hpp"

#include "common/logging.hpp"
#include "cpputil/hstring.h"
#include "device/plugin_perm.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>

using nlohmann::json;

namespace {

bool actorOwnsDevid(const AdminDeps& d, const AdminActor& a, const std::string& devid) {
    if (devid.empty()) return false;
    if (a.is_client) {
        long long t = 0;
        if (d.db == nullptr || !d.db->deviceTenant(devid, t) || t != a.tenant_id) return false;
    }
    if (a.super || a.all_devices) return true;
    return a.devices.count(devid) > 0;
}

bool actorHasPerm(const AdminActor& a, const std::string& key) {
    return a.super || a.perms.count(key) > 0;
}

std::string pluginAuditActor(const AiProfile& prof) {
    if (!prof.actor_label.empty()) return prof.actor_label;
    return "ai:assistant";
}

// 发一次 SYSOP 并等结果；与 HTTP 入口同一套在线/能力判断语义。
bool sysopRoundTrip(const AdminDeps& d, const std::string& devid, const std::string& op,
                    const json& params, int wait_ms, std::string& body, std::string& err) {
    if (d.relay == nullptr) {
        err = "relay 未连接";
        return false;
    }
    std::string online = callRelayVia(d, [d, &devid]() {
        return d.relay->agentOnline(devid.c_str()) ? std::string("1") : std::string("0");
    });
    if (online != "1") {
        err = "设备离线或不存在";
        return false;
    }
    int cap = -1;
    callRelayVia(d, [d, &devid, &cap]() {
        cap = d.relay->agentSysopCap(devid.c_str());
        return std::string("1");
    });
    if (cap != 1) {
        err = "agent 不支持插件通道（版本过旧）";
        return false;
    }
    json payload;
    payload["op"] = op;
    payload["params"] = params;
    std::string js = payload.dump();
    uint32_t rid = 0;
    std::string serr;
    bool sent = callRelayVia(d, [d, &devid, &js, &rid, &serr]() {
                    return d.relay->startSysopQuery(devid.c_str(), js, rid, serr) ? std::string("1")
                                                                                 : std::string("0");
                }) == "1";
    if (!sent) {
        err = serr.empty() ? "无法下发到设备" : serr;
        return false;
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        std::string out = callRelayVia(d, [d, rid]() { return d.relay->takeSysopResult(rid); });
        if (!out.empty()) {
            body = std::move(out);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    err = "设备响应超时";
    return false;
}

// 拉一次 plugin_list 刷新 op 的 perm/timeout 缓存（失败不致命，继续用兜底等待时长）。
void refreshPluginCache(const AdminDeps& d, const std::string& devid) {
    std::string body, err;
    if (!sysopRoundTrip(d, devid, "plugin_list", json::object(), 10000, body, err) || body.empty()) return;
    pluginperm::cachePluginList(devid, body);
}

}  // namespace

bool aiAgentPluginComplete(const AdminDeps& d, const AiProfile& prof, const json& messages,
                           int timeout_s, json& out, std::string& err) {
    if (!prof.is_agent) {
        err = "当前 provider 不是 agent-plugin";
        return false;
    }
    const std::string devid = prof.agent_devid;
    const std::string plugin = prof.agent_plugin;
    const std::string op = prof.agent_op.empty() ? std::string("run") : prof.agent_op;
    auto audit = [&](const std::string& result, const std::string& detail) {
        if (d.audit == nullptr) return;
        aiAudit(*d.audit, pluginAuditActor(prof), "ai.agent.plugin", "device", devid, result,
                clampText(plugin + "/" + op + " " + detail, 300), "");
    };
    if (!prof.actor_set) {
        err = "缺少请求身份快照";
        audit("error", err);
        return false;
    }
    if (!actorOwnsDevid(d, prof.actor, devid)) {
        err = "设备不在授权范围内";
        audit("error", err);
        return false;
    }
    if (!actorHasPerm(prof.actor, "device.plugin.read")) {
        err = "缺少 device.plugin.read 权限";
        audit("error", err);
        return false;
    }
    if (prof.agent_write) {
        std::string need = pluginWritePerm(devid, plugin, op);
        if (!actorHasPerm(prof.actor, need)) {
            err = "缺少 " + need + " 权限";
            audit("error", err);
            return false;
        }
    }

    json params;
    params["prompt"] = aiCliPrompt(messages);
    if (!prof.agent_type.empty()) params["agent"] = prof.agent_type;
    if (!prof.agent_mode.empty()) params["mode"] = prof.agent_mode;
    if (!prof.agent_permission_mode.empty()) params["permission_mode"] = prof.agent_permission_mode;
    if (!prof.model.empty()) params["model"] = prof.model;
    if (timeout_s > 0) {
        int tmo = timeout_s * 1000 - 3000;
        if (tmo < 1000) tmo = 1000;
        if (op == "run" && tmo > 115000) tmo = 115000;
        if (op == "job_start" && tmo > 3600000) tmo = 3600000;
        params["timeout_ms"] = tmo;
    }

    // 先确保有该 op 的声明等待时长；缓存没有就拉一次 plugin_list。
    int tmo_decl = 0;
    if (!pluginperm::cachedOpTimeoutMs(devid, plugin, op, tmo_decl))
        refreshPluginCache(d, devid);
    int wait_ms = pluginCallWaitMs(devid, plugin, op);
    if (timeout_s > 0) {
        int budget = timeout_s * 1000 + 3000;
        if (wait_ms > budget) wait_ms = budget;
    }
    if (wait_ms < 5000) wait_ms = 5000;

    json inner;
    inner["id"] = plugin;
    inner["op"] = op;
    inner["params"] = params;
    std::string body;
    if (!sysopRoundTrip(d, devid, prof.agent_write ? "plugin_call_write" : "plugin_call", inner,
                        wait_ms, body, err)) {
        audit("error", err);
        return false;
    }
    json r = json::parse(body, nullptr, false);
    if (r.is_discarded() || !r.is_object()) {
        err = "设备返回了无法解析的结果";
        audit("error", err);
        return false;
    }
    if (!r.value("ok", false)) {
        err = r.value("error", std::string("Agent 插件调用失败"));
        if (err.empty()) err = "Agent 插件调用失败";
        audit("error", err);
        return false;
    }
    std::string content;
    std::string used_model;
    if (r.contains("data")) {
        const json& data = r["data"];
        if (data.is_string()) {
            content = data.get<std::string>();
        } else if (data.is_object()) {
            if (data.contains("reply") && data["reply"].is_string())
                content = data["reply"].get<std::string>();
            else if (data.contains("text") && data["text"].is_string())
                content = data["text"].get<std::string>();
            else if (data.contains("content") && data["content"].is_string())
                content = data["content"].get<std::string>();
            if (data.contains("model") && data["model"].is_string())
                used_model = data["model"].get<std::string>();
            if (data.contains("agent") && data["agent"].is_string() && used_model.empty())
                used_model = data["agent"].get<std::string>();
        }
    }
    if (hv::trim(content).empty()) {
        err = "Agent 插件没有返回内容";
        audit("error", err);
        return false;
    }
    json msg = json::object();
    msg["role"] = "assistant";
    msg["content"] = content;
    json ch = json::object();
    ch["message"] = msg;
    ch["finish_reason"] = "stop";
    out = json::object();
    out["choices"] = json::array({ch});
    out["model"] = prof.model.empty() ? (used_model.empty() ? prof.provider : used_model) : prof.model;
    audit("ok", prof.model.empty() ? std::string() : ("model=" + prof.model));
    return true;
}
bool aiAgentPluginCall(const AdminDeps& d, const AdminActor& actor, const std::string& devid,
                       const std::string& plugin, const std::string& op, bool write,
                       const json& params, int wait_ms, json& out, std::string& err) {
    auto audit = [&](const std::string& result, const std::string& detail) {
        if (d.audit == nullptr) return;
        std::string who = actor.username.empty() ? std::string("ai:assistant") : actor.username;
        if (!actor.ai_actor.empty()) who = actor.ai_actor + "|" + who;
        aiAudit(*d.audit, who, "ai.agent.plugin", "device", devid, result,
                clampText(plugin + "/" + op + " " + detail, 300), "");
    };
    if (devid.empty() || plugin.empty() || op.empty()) {
        err = "缺少设备或插件参数";
        return false;
    }
    if (!actorOwnsDevid(d, actor, devid)) {
        err = "设备不在授权范围内";
        audit("error", err);
        return false;
    }
    if (!actorHasPerm(actor, "device.plugin.read")) {
        err = "缺少 device.plugin.read 权限";
        audit("error", err);
        return false;
    }
    if (write) {
        std::string need = pluginWritePerm(devid, plugin, op);
        if (!actorHasPerm(actor, need)) {
            err = "缺少 " + need + " 权限";
            audit("error", err);
            return false;
        }
    }
    json inner;
    inner["id"] = plugin;
    inner["op"] = op;
    inner["params"] = params;
    if (wait_ms < 1000) wait_ms = 1000;
    if (wait_ms > 125000) wait_ms = 125000;
    std::string body;
    if (!sysopRoundTrip(d, devid, write ? "plugin_call_write" : "plugin_call", inner, wait_ms,
                        body, err)) {
        audit("error", err);
        return false;
    }
    json r = json::parse(body, nullptr, false);
    if (r.is_discarded() || !r.is_object()) {
        err = "设备返回了无法解析的结果";
        audit("error", err);
        return false;
    }
    if (!r.value("ok", false)) {
        err = r.value("error", std::string("插件调用失败"));
        if (err.empty()) err = "插件调用失败";
        audit("error", err);
        return false;
    }
    out = r.contains("data") ? r["data"] : json::object();
    audit("ok", "");
    return true;
}
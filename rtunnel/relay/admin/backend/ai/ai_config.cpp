// AI 模型配置接口：读取配置、保存厂商/模型、设置与清除密钥。
#include "ai/ai_internal.hpp"

#include "core/api_reply.hpp"
#include "device/plugin_perm.hpp"
#include "cpputil/hstring.h"

#include <string>

using nlohmann::json;

void handleAiConfigGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string subject = aiSubject(currentActorSnapshot());
    AiProfile p = loadAiProfile(*d.db, d.cfg->db_path, subject);
    json j;
    j["subject"] = subject;
    j["saved"] = p.saved;
    j["provider"] = p.provider;
    j["endpoint"] = p.endpoint;
    j["model"] = p.model;
    j["key_set"] = p.key_set;
    j["key_hint"] = p.key_hint;
    j["key_updated_ms"] = p.key_updated_ms;
    j["insecure"] = p.insecure;
    j["kind"] = p.is_agent ? "agent" : (p.is_cli ? "cli" : "http");
    j["command"] = p.cli_command;
    j["agent_devid"] = p.agent_devid;
    j["agent_plugin"] = p.agent_plugin;
    j["agent_op"] = p.agent_op;
    j["agent_write"] = p.agent_write;
    // 前端只需要知道“能不能直接用”，不用自己拼判断
    j["ready"] = p.ready();
    j["providers"] = providerCatalog();
    // 当前账号实际可用的工具数（toolDefsFor 会按权限裁剪）
    j["tools"] = (int)toolDefsFor(aiSnapshotIn(d)).size();
    j["tools_total"] = (int)toolDefs().size();
    apiJson(ctx, j);
}

// 只接受三件事：provider、model、可选的 endpoint 覆盖（自定义/网关时需要）。
// max_tokens/temperature/timeout 之类不再暴露：运维答问题用默认值足够，
// 暴露出来只会让人不知道该填什么。
void handleAiConfigSet(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& /*role*/) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台再配置模型");
        return;
    }
    json req;
    if (!reqObj(ctx, req)) return;
    AiProfile cur = loadAiProfile(*d.db, d.cfg->db_path, subject);
    std::string provider = hv::trim(req.value("provider", cur.provider));
    if (provider.empty()) provider = "deepseek";
    const ProviderDef* def = findProvider(provider);
    if (def == nullptr) {
        apiBad(ctx, "未知的 provider: " + provider);
        return;
    }

    const bool is_cli = def->kind != nullptr && std::string(def->kind) == "cli";
    const bool is_agent = def->kind != nullptr && std::string(def->kind) == "agent";
    std::string endpoint = req.contains("endpoint") && req["endpoint"].is_string()
                               ? hv::trim(req["endpoint"].get<std::string>())
                               : cur.endpoint;
    std::string model = req.contains("model") && req["model"].is_string()
                            ? hv::trim(req["model"].get<std::string>())
                            : cur.model;
    std::string agent_devid, agent_plugin, agent_op;
    bool agent_write = true;
    if (is_agent) {
        auto pick = [&](const char* key, const std::string& fallback) {
            if (req.contains(key) && req[key].is_string())
                return hv::trim(req[key].get<std::string>());
            return fallback;
        };
        agent_devid = pick("agent_devid", provider == cur.provider ? cur.agent_devid : std::string());
        agent_plugin = pick("agent_plugin", provider == cur.provider ? cur.agent_plugin : std::string());
        agent_op = pick("agent_op", provider == cur.provider ? cur.agent_op : std::string("run"));
        if (req.contains("agent_write") && req["agent_write"].is_boolean())
            agent_write = req["agent_write"].get<bool>();
        else if (provider == cur.provider)
            agent_write = cur.agent_write;
        else
            agent_write = true;
        if (agent_op.empty()) agent_op = "run";
        if (agent_devid.empty()) {
            apiBad(ctx, "请选择目标设备");
            return;
        }
        if (agent_devid.size() > 64) {
            apiBad(ctx, "设备 id 过长");
            return;
        }
        for (unsigned char c : agent_devid) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_' || c == ':')) {
                apiBad(ctx, "设备 id 含非法字符");
                return;
            }
        }
        auto identOk = [](const std::string& v) {
            if (v.empty() || v.size() > 64) return false;
            for (unsigned char c : v) {
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '-' || c == '_'))
                    return false;
            }
            return true;
        };
        if (!identOk(agent_plugin)) {
            apiBad(ctx, "请填写合法的插件 id（字母/数字/-/_）");
            return;
        }
        if (!identOk(agent_op)) {
            apiBad(ctx, "请填写合法的插件操作名（字母/数字/-/_）");
            return;
        }
        if (!req.contains("model") && provider != cur.provider) model.clear();
        if (model.size() > 128) {
            apiBad(ctx, "模型名过长");
            return;
        }
        AdminActor actor = currentActorSnapshot();
        long long tenant = 0;
        if (d.db == nullptr || !d.db->deviceTenant(agent_devid, tenant)) {
            apiBad(ctx, "设备不存在: " + agent_devid);
            return;
        }
        if (actor.is_client && tenant != actor.tenant_id) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
            return;
        }
        if (!(actor.super || actor.all_devices || actor.devices.count(agent_devid) > 0)) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
            return;
        }
        if (!(actor.super || actor.perms.count("device.plugin.read") > 0)) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "缺少 device.plugin.read 权限");
            return;
        }
        if (agent_write) {
            std::string need = pluginWritePerm(agent_devid, agent_plugin, agent_op);
            if (!(actor.super || actor.perms.count(need) > 0)) {
                apiError(ctx, HTTP_STATUS_FORBIDDEN, "缺少 " + need + " 权限");
                return;
            }
        }
        endpoint.clear();
    } else if (is_cli) {
        // CLI 提供方的 endpoint 字段是可执行文件/命令覆盖；空表示用服务商默认命令
        if (!req.contains("endpoint") && provider != cur.provider) endpoint.clear();
        if (endpoint.size() > 300) {
            apiBad(ctx, "CLI 命令过长");
            return;
        }
        for (unsigned char c : endpoint) {
            if (c < 0x20 || c == 0x7f) {
                apiBad(ctx, "CLI 命令不能包含控制字符或换行");
                return;
            }
        }
        if (endpoint.empty() && (def->command == nullptr || def->command[0] == '\0')) {
            apiBad(ctx, "自定义 CLI 需要填写可执行文件路径或命令名");
            return;
        }
        // 模型可选：留空就用 CLI 自己的默认模型
        if (!req.contains("model") && provider != cur.provider) model = def->model;
        if (model.size() > 128) {
            apiBad(ctx, "模型名过长");
            return;
        }
    } else {
        // 换厂商时没给地址：用该厂商的预置地址
        if (endpoint.empty() || (provider != cur.provider && !req.contains("endpoint")))
            endpoint = def->endpoint;
        if (endpoint.empty()) {
            apiBad(ctx, "自定义厂商需要填写接口地址（…/v1）");
            return;
        }
        if (endpoint.rfind("http://", 0) != 0 && endpoint.rfind("https://", 0) != 0) {
            apiBad(ctx, "接口地址必须以 http:// 或 https:// 开头");
            return;
        }
        if (endpoint.size() > 300) {
            apiBad(ctx, "接口地址过长");
            return;
        }
        if (model.empty() || (provider != cur.provider && !req.contains("model")))
            model = def->model;
        if (model.empty()) {
            apiBad(ctx, "请填写模型名");
            return;
        }
        if (model.size() > 128) {
            apiBad(ctx, "模型名过长");
            return;
        }
    }

    json adv = json::object();
    bool insecure = req.contains("insecure") && req["insecure"].is_boolean()
                        ? req["insecure"].get<bool>()
                        : cur.insecure;
    if (insecure) adv["insecure"] = true;
    if (is_agent) {
        adv["agent_devid"] = agent_devid;
        adv["agent_plugin"] = agent_plugin;
        adv["agent_op"] = agent_op;
        adv["agent_write"] = agent_write;
    }

    std::string err;
    if (!d.db->aiProfileSave(subject, provider, endpoint, model, adv.dump(), err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "db error" : err);
        return;
    }
    std::string detail = provider + " / " + model;
    if (is_agent) detail += " " + agent_devid + ":" + agent_plugin + "/" + agent_op;
    writeAuditEx(d, "ai.profile", "ai", subject, "ok", detail);
    handleAiConfigGet(d, ctx);
}

void handleAiKeySet(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& /*role*/) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台再配置模型");
        return;
    }
    json req;
    if (!reqObj(ctx, req)) return;
    std::string key = hv::trim(req.value("key", std::string()));
    if (key.empty()) {
        apiBad(ctx, "API Key 不能为空");
        return;
    }
    if (key.size() > 512) {
        apiBad(ctx, "API Key 过长");
        return;
    }
    if (key.find_first_of(" \t\r\n") != std::string::npos) {
        apiBad(ctx, "API Key 里不能有空格或换行，请检查是否多粘了内容");
        return;
    }
    std::string err;
    std::string kp = aiKeyPath(d.cfg->db_path, subject);
    if (!writeAiKey(kp, key, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    long long now = AdminDb::nowMs();
    std::string hint = keyHint(key);
    if (!d.db->aiProfileSetKey(subject, hint, now, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "db error" : err);
        return;
    }
    // 审计只记指纹，不记内容
    writeAuditEx(d, "ai.key.set", "ai", subject, "ok", "更新模型密钥 " + hint);
    handleAiConfigGet(d, ctx);
}

void handleAiKeyClear(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& /*role*/) {
    std::string subject = aiSubject(currentActorSnapshot());
    if (subject.empty()) {
        apiError(ctx, HTTP_STATUS_UNAUTHORIZED, "请先登录管理台再配置模型");
        return;
    }
    std::string err;
    std::string kp = aiKeyPath(d.cfg->db_path, subject);
    if (!writeAiKey(kp, std::string(), err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    d.db->aiProfileSetKey(subject, std::string(), 0, err);
    writeAuditEx(d, "ai.key.clear", "ai", subject, "ok", "清除模型密钥");
    handleAiConfigGet(d, ctx);
}

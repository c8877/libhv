// AI 模型配置接口：读取配置、保存厂商/模型、设置与清除密钥。
#include "ai/ai_internal.hpp"

#include "core/api_reply.hpp"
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
    j["kind"] = p.is_cli ? "cli" : "http";
    j["command"] = p.cli_command;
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
    std::string endpoint = req.contains("endpoint") && req["endpoint"].is_string()
                               ? hv::trim(req["endpoint"].get<std::string>())
                               : cur.endpoint;
    std::string model = req.contains("model") && req["model"].is_string()
                            ? hv::trim(req["model"].get<std::string>())
                            : cur.model;
    if (is_cli) {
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

    std::string err;
    if (!d.db->aiProfileSave(subject, provider, endpoint, model, adv.dump(), err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "db error" : err);
        return;
    }
    writeAuditEx(d, "ai.profile", "ai", subject, "ok", provider + " / " + model);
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

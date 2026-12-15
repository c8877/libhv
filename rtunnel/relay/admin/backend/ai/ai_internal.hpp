// AI 助手内部接口：ai_common / ai_tools / ai_chat / ai_config / ai_sessions 之间共用的
// 类型与函数。handler 与 aiSnapshotIn 的声明在 core/admin_types.hpp（全模块共用）。
#pragma once

#include "core/admin_server.hpp"
#include "cpputil/json.hpp"

#include <cstddef>
#include <string>

// 预置厂商：用户只需要选一家、填 key；模型名有默认值，想换随手改。
struct ProviderDef {
    const char* key;
    const char* label;
    const char* endpoint;
    const char* model;
    const char* hint;
};

// 每个账号一份模型配置；密钥只在文件里，key 字段仅本进程内使用，不回给接口
struct AiProfile {
    std::string provider = "deepseek";
    std::string endpoint;
    std::string model;
    std::string key;
    std::string key_hint;
    long long   key_updated_ms = 0;
    bool        key_set = false;
    bool        insecure = false;
    bool        saved = false;

    // 三项齐了才算可用；缺哪项由调用方给具体提示
    bool ready() const { return !endpoint.empty() && !model.empty() && key_set; }

    // 缺什么就说缺什么，不要笼统地报“配置不完整”
    std::string missing() const {
        if (endpoint.empty()) return "还没配置模型：请在「AI 助手 → 模型设置」里选一家服务商";
        if (model.empty()) return "还没填模型名：请在「AI 助手 → 模型设置」里补上";
        if (!key_set) return "还没填 API Key：请在「AI 助手 → 模型设置」里保存密钥";
        return std::string();
    }
};

std::string aiSubject(const AdminActor& a);

// 截断文本到 max_bytes（按 UTF-8 边界，不切坏字符；截断时补省略号）
std::string clampText(std::string s, size_t max_bytes);
// 表单字段 key 校验：页面 v-model 里有 argvText/usesPid 这类驼峰，必须放行
bool fieldKeyOk(const std::string& k);
std::string aiKeyDir(const std::string& db_path);
std::string aiKeyPath(const std::string& db_path, const std::string& subject);
bool ensureKeyDir(const std::string& dir);
std::string readAiKey(const std::string& path);
bool writeAiKey(const std::string& path, const std::string& key, std::string& err);
bool aiCan(const AiActor& a, const char* key);
const ProviderDef* findProvider(const std::string& key);
nlohmann::json providerCatalog();
AiProfile loadAiProfile(AdminDb& db, const std::string& db_path, const std::string& subject);
std::string keyHint(const std::string& key);
nlohmann::json toolDefs();
nlohmann::json toolDefsFor(const AiActor& a);
void aiAudit(AuditLog& log, const std::string& actor, const std::string& action,
             const std::string& target_type, const std::string& target_id,
             const std::string& result, const std::string& detail, const std::string& op_id);
bool aiRunToolIn(const AdminDeps& d, const AiActor& a, const std::string& name,
                 const nlohmann::json& args, std::string& out, std::string& err);

// 按 form_key 取提示词库里的那一行（fields/prompt/chips/enabled）；没有就返回空对象。
nlohmann::json aiFormResolve(AdminDb& db, const std::string& form_key);

// 建议的确定性校验（ai_form_rules.cpp）：空串=通过，否则是失败原因。
// 失败会带着原因重试一次，仍不过就拒绝，不给“看着对”的值。
std::string aiValidateSuggestion(const std::string& form_key, const nlohmann::json& field_defs,
                                 const nlohmann::json& suggested, const nlohmann::json& values,
                                 const nlohmann::json& context);

// 单次纯文本补全（不带工具）：表单辅助这类“给一段 JSON 就回来”的调用用它。
bool aiModelJson(const std::string& endpoint, const std::string& key, const std::string& model,
                 const nlohmann::json& messages, int max_tokens, double temperature,
                 int timeout_s, bool insecure, nlohmann::json& out, std::string& err);

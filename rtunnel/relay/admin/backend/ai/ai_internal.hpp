// AI 助手内部接口：ai_common / ai_tools / ai_chat / ai_config / ai_sessions 之间共用的
// 类型与函数。handler 与 aiSnapshotIn 的声明在 core/admin_types.hpp（全模块共用）。
#pragma once

#include "core/admin_server.hpp"
#include "cpputil/json.hpp"

#include <cstddef>
#include <functional>
#include <string>

// 预置厂商：用户只需要选一家、填 key；模型名有默认值，想换随手改。
struct ProviderDef {
    const char* key;
    const char* label;
    const char* endpoint;
    const char* model;
    const char* hint;
    const char* kind;      // "http"（OpenAI 兼容接口）或 "cli"（本地子进程）
    const char* command;   // kind=cli 时默认命令；空表示必须由 endpoint 覆盖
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
    // kind=cli 的 provider：不要求 endpoint/key，只要求有可执行命令
    bool        is_cli = false;
    std::string cli_command;
    // kind=agent 的 provider：经设备端 agent 插件执行编程 CLI
    bool        is_agent = false;
    std::string agent_devid;
    std::string agent_plugin;
    std::string agent_op = "run";
    bool        agent_write = true;
    // 设备端 coding-agent 里要使用的 Agent 名（codebuddy/kimi/deepseek 等）；空则用其默认
    std::string agent_type;
    std::string agent_mode;             // 工作模式（Agent 预设/组合），IDE 本次请求的覆盖值。
    std::string agent_permission_mode;  // 执行权限（沙箱/审批），与工作模式独立，不写入全局模型配置。
    // 请求线程快照（后台线程里 tl_actor 为空，鉴权/归属必须用这份）
    AdminActor  actor;
    bool        actor_set = false;
    std::string actor_label;

    // HTTP 要求地址/模型/密钥三项齐；CLI 只要求命令非空；Agent 插件要求设备+插件+操作
    bool ready() const {
        if (is_agent) return !agent_devid.empty() && !agent_plugin.empty() && !agent_op.empty();
        if (is_cli) return !cli_command.empty();
        return !endpoint.empty() && !model.empty() && key_set;
    }

    // 缺什么就说缺什么，不要笼统地报"配置不完整"
    std::string missing() const {
        if (is_agent) {
            if (agent_devid.empty()) return "还没选择目标设备：请在「AI 助手 → 模型设置」里配置 Agent 插件";
            if (agent_plugin.empty()) return "还没填插件 id：请在「AI 助手 → 模型设置」里配置 Agent 插件";
            if (agent_op.empty()) return "还没填插件操作名：请在「AI 助手 → 模型设置」里配置 Agent 插件";
            return std::string();
        }
        if (is_cli) {
            if (cli_command.empty())
                return "还没配置 CLI 命令：请在「AI 助手 → 模型设置」里填写可执行文件路径";
            return std::string();
        }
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
// HTTP 与 CLI 两种 provider 共用这一入口，按 prof.is_cli 分流。
bool aiModelJson(const AdminDeps& d, const AiProfile& prof, const nlohmann::json& messages,
                 int max_tokens, double temperature, int timeout_s,
                 nlohmann::json& out, std::string& err);

// 把对话消息拼成单条 CLI 提示词（CLI 与 Agent 插件共用）
std::string aiCliPrompt(const nlohmann::json& messages);
// Agent 插件 provider 执行：经设备端插件（plugin_call[_write]）调用编程 CLI
bool aiAgentPluginComplete(const AdminDeps& d, const AiProfile& prof,
                           const nlohmann::json& messages, int timeout_s,
                           nlohmann::json& out, std::string& err);
// 直接调用设备插件某个 op（走同样的设备归属/权限校验），成功时 out=data
bool aiAgentPluginCall(const AdminDeps& d, const AdminActor& actor, const std::string& devid,
                       const std::string& plugin, const std::string& op, bool write,
                       const nlohmann::json& params, int wait_ms, nlohmann::json& out,
                       std::string& err);

// CLI provider 执行：拼提示词 → 启动子进程 → 解析输出 → 组装 choices[0].message
bool aiCliComplete(const AiProfile& prof, const nlohmann::json& messages, int timeout_s,
                   nlohmann::json& out, std::string& err);

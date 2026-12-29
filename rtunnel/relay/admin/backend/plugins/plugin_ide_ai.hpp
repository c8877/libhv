// 插件 IDE 分阶段 AI 调用：目标设备编程 Agent（或全局模型）+ 提示词库 + 运行统计。
#pragma once

#include "core/admin_types.hpp"
#include "plugins/plugin_ide_prompts.hpp"
#include "cpputil/json.hpp"

#include <functional>
#include <string>

namespace pluginideai {

struct Input {
    AdminActor actor;
    std::string actor_label;          // 审计展示名（后台线程无法读 thread_local）
    nlohmann::json target = nlohmann::json::object(); // devid/agent/model/timeout_ms
    std::string stage = "generate";   // generate/develop/debug/compile_fix/verify
    std::string mode = "generate";    // generate/refine
    bool revise = false;               // develop 针对现有实现，允许同步修订操作与界面契约
    std::string intent;
    std::string error;
    std::string kind_hint = "agent";
    std::string plugin_id;
    nlohmann::json feedback_context = nlohmann::json::object();
    nlohmann::json current = nlohmann::json::object();
    long long project_id = 0;
    pluginideprompt::ActivePrompt prompt_snapshot;
    bool blind = false;
    bool allow_clarification = false;
    nlohmann::json clarification_context;
    // 流水线提供设备补全传输；独立 IDE 操作仍走同步 provider。
    std::function<bool(const nlohmann::json&, int, nlohmann::json&, std::string&)> device_complete;
};

struct Output {
    bool ok = false;
    nlohmann::json spec = nlohmann::json::object();
    nlohmann::json analysis = nlohmann::json::object();
    nlohmann::json issues = nlohmann::json::array();
    nlohmann::json notes = nlohmann::json::array();
    std::string summary;
    std::string clarification;
    std::string raw_content;
    std::string model;
    std::string devid;
    std::string agent;
    std::string error;
    long long prompt_id = 0;
    int prompt_version = 0;
    long long duration_ms = 0;
};

bool analyzeConversationImages(const AdminDeps& d, const AdminActor& actor, long long project_id,
                               long long message_id, const std::string& intent,
                               nlohmann::json& evidence, std::string& err);

// 同步调用（在后台线程执行）；执行提示词渲染、模型/Agent 调用、spec 校验、运行记录与统计更新。
bool call(const AdminDeps& d, const Input& in, Output& out);

// 用自定义 system/user 文本调用（提示词 iterate 等复用目标解析与运行记录）。
bool callRaw(const AdminDeps& d, const AdminActor& actor, const std::string& actor_label,
             const nlohmann::json& target, const std::string& stage, const nlohmann::json& payload,
             const std::string& custom_system, const std::string& custom_user, int max_tokens,
             nlohmann::json& doc, std::string& content, std::string& model_used,
             long long& prompt_id, int& prompt_version, std::string& devid, std::string& agent,
             std::string& error);

} // namespace pluginideai

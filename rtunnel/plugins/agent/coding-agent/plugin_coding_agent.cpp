// 编程 Agent 插件（coding-agent）：在设备上执行编程 CLI，把提示词交给
// codebuddy-code / kimi / deepseek-harness / dsh / 自定义包装器，解析输出后返回纯文本。
// 配置存插件数据目录 config.json（0600）；不依赖 libhv，只链接 libc 与头文件库。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

using nlohmann::json;

extern char** environ;

namespace {

const int kMaxTimeoutMs = 115000;
const int kDefaultTimeoutMs = 60000;
const int kAsyncDefaultTimeoutMs = 1800000;
const int kAsyncMaxTimeoutMs = 3600000;
const size_t kMaxActiveJobs = 4;
const size_t kMaxKeptJobs = 64;
const size_t kMaxPromptBytes = 256 * 1024;
const size_t kDefaultMaxOutputBytes = 65536;
const size_t kMaxOutputBytes = 65536;
const size_t kMaxCaptureBytes = 2 * 1024 * 1024;
const size_t kMaxResultJsonBytes = 180 * 1024;

std::string g_data_dir;
std::mutex g_mu;

const char* kOps = R"JSON([
 {
  "name": "about",
  "title": "说明",
  "write": false,
  "timeout_ms": 5000
 },
 {
  "name": "probe",
  "title": "探测编程 CLI",
  "write": false,
  "timeout_ms": 60000
 },
 {
  "name": "runtime",
  "title": "读取 Node/NPM 运行环境",
  "write": false,
  "timeout_ms": 15000
 },
 {
  "name": "agent_status",
  "title": "读取单个编程 Agent 版本与可升级版本",
  "write": false,
  "timeout_ms": 60000
 },
 {
  "name": "config_get",
  "title": "读取 Agent 配置",
  "write": false,
  "timeout_ms": 5000
 },
 {
  "name": "config_set",
  "title": "保存 Agent 配置",
  "write": true,
  "timeout_ms": 5000
 },
 {
  "name": "install",
  "title": "安装编程 Agent",
  "write": true,
  "timeout_ms": 300000
 },
 {
  "name": "update",
  "title": "更新编程 Agent",
  "write": true,
  "timeout_ms": 300000
 },
 {
  "name": "sessions",
  "title": "读取编程 Agent 会话历史",
  "write": false,
  "timeout_ms": 30000
 },
 {
  "name": "session_get",
  "title": "读取编程 Agent 会话消息",
  "write": false,
  "timeout_ms": 30000
 },
 {
  "name": "run",
  "title": "执行编程 Agent",
  "write": true,
  "timeout_ms": 120000
 },
 {
  "name": "job_start",
  "title": "提交异步编程任务",
  "write": true,
  "timeout_ms": 10000
 },
 {
  "name": "job_get",
  "title": "查询异步编程任务",
  "write": true,
  "timeout_ms": 10000
 },
 {
  "name": "job_list",
  "title": "列出异步编程任务",
  "write": true,
  "timeout_ms": 10000
 },
 {
  "name": "job_cancel",
  "title": "取消异步编程任务",
  "write": true,
  "timeout_ms": 10000
 }
])JSON";

json modelOptionList(const std::string& agent) {
    auto opt = [](const std::string& value, const std::string& label) {
        return json{{"label", label}, {"value", value}};
    };
    json arr = json::array();
    if (agent == "codebuddy") {
        const char* ids[] = {
            "hy4std", "hy4.1-flash", "hy4.1-flash-paid", "deepseek-v4.1-flash",
            "deepseek-v4-pro", "minimax-m4", "minimax-m4-highspeed", "qwen4-max",
            "kimi-k3.2-flash", "kimi-k3.1-pro-highspeed", "kimi-k3.1-pro",
            "glm-5.4", "glm-5.3", "glm-5.3-flash", "step-5", "mimo-v2.6-pro",
            "custom-local:auto", "custom-local:deepseek-v4.1-flash",
            "custom-local:deepseek-v4-pro", "custom-local:minimax-m4",
            "custom-local:kimi-k3.1-pro", "custom-local:glm-5.4"};
        for (const char* id : ids) arr.push_back(opt(id, id));
    } else if (agent == "kimi") {
        arr.push_back(opt("deepseek/deepseek-flash", "DeepSeek V4.1 Flash（deepseek/deepseek-flash）"));
        arr.push_back(opt("deepseek/deepseek-v4-flash", "DeepSeek V4 Flash（deepseek/deepseek-v4-flash）"));
        arr.push_back(opt("deepseek/deepseek-v4-pro", "DeepSeek V4 Pro（deepseek/deepseek-v4-pro）"));
        arr.push_back(opt("kimi-code/k3.1-pro-highspeed", "Kimi K3.1 Pro Highspeed（kimi-code/k3.1-pro-highspeed）"));
        arr.push_back(opt("kimi-code/k3.1-pro", "Kimi K3.1 Pro（kimi-code/k3.1-pro）"));
        arr.push_back(opt("kimi-code/k3", "Kimi K3（kimi-code/k3）"));
        arr.push_back(opt("kimi-code/kimi-for-coding", "Kimi for Coding（kimi-code/kimi-for-coding）"));
    } else if (agent == "deepseek") {
        arr.push_back(opt("deepseek-flash", "DeepSeek V4.1 Flash（deepseek-flash）"));
        arr.push_back(opt("deepseek-v4-pro", "DeepSeek V4 Pro（deepseek-v4-pro）"));
    }
    return arr;
}

json permissionOptions(const std::string& agent) {
    auto opt = [](const char* value, const char* label) {
        return json{{"value", value}, {"label", label}};
    };
    json options = json::array();
    if (agent == "codebuddy") {
        options.push_back(opt("acceptEdits", "自动接受编辑（acceptEdits）"));
        options.push_back(opt("plan", "仅规划 / 只读（plan）"));
        options.push_back(opt("dontAsk", "未授权直接拒绝（dontAsk）"));
        options.push_back(opt("bypassPermissions", "跳过权限检查（bypassPermissions）"));
        options.push_back(opt("auto", "自动模式（auto）"));
    } else if (agent == "kimi") {
        options.push_back(opt("yolo", "YOLO（-y / --yolo）"));
        options.push_back(opt("auto", "全部自动（--auto）"));
        options.push_back(opt("plan", "仅规划（--plan）"));
    } else if (agent == "deepseek") {
        options.push_back(opt("read-only", "只读（read-only）"));
        options.push_back(opt("workspace-write", "工作区可写（workspace-write）"));
        options.push_back(opt("danger-full-access", "完全访问（danger-full-access）"));
    }
    return options;
}

// 工作模式 = Agent 组合/预设（用哪些工具、系统提示词与调用工作流），与执行权限（沙箱/审批）完全独立。
// deepseek: dsh --profile sdk-preset 的 agent-preset-registry 默认预设；
// codebuddy: --tool-mode（标准 cli / PTC / 极简 / 创造）；kimi 没有等价的工作模式预设。
json modeOptions(const std::string& agent) {
    auto opt = [](const char* value, const char* label) {
        return json{{"value", value}, {"label", label}};
    };
    json options = json::array();
    if (agent == "codebuddy") {
        options.push_back(opt("cli", "标准模式（cli）"));
        options.push_back(opt("ptc", "PTC 模式（ptc）"));
        options.push_back(opt("minimal", "极简模式（minimal）"));
        options.push_back(opt("create", "创造模式（create）"));
    } else if (agent == "deepseek") {
        options.push_back(opt("standard", "标准模式（standard）"));
        options.push_back(opt("chat", "对话模式（chat）"));
        options.push_back(opt("ptc", "PTC 模式（ptc）"));
        options.push_back(opt("minimal", "极简模式（minimal）"));
        options.push_back(opt("cordis", "Cordis 模式（cordis）"));
    }
    return options;
}

std::string defaultModeFor(const std::string& agent) {
    if (agent == "deepseek") return "standard";
    if (agent == "codebuddy") return "cli";
    return std::string();
}

std::string buildUiJson() {
    auto agentLabel = [](const std::string& agent) -> std::string {
        if (agent == "codebuddy") return "codebuddy（codebuddy-code）";
        if (agent == "kimi") return "kimi（kimi-code）";
        if (agent == "deepseek") return "deepseek（deepseek-harness / dsh）";
        return "custom（自定义）";
    };
    auto opt = [](const std::string& value, const std::string& label) {
        return json{{"label", label}, {"value", value}};
    };
    auto modelOptions = [&](const std::string& agent) { return modelOptionList(agent); };
    auto configFieldsFor = [&](const std::string& agent) {
        json fields = json::array();
        std::string keyHint, basePlaceholder, baseHint, modelHint, specHint, permHint, modeHint;
        if (agent == "codebuddy") {
            keyHint = "保存到插件数据目录（0600），运行写 CODEBUDDY_API_KEY；不回显";
            basePlaceholder = "如 https://api.example.com/v1，留空用 CLI 默认";
            baseHint = "保存空值会清除；运行写 CODEBUDDY_BASE_URL";
            modelHint = "运行时追加 --model <ID>；可下拉选择或直接输入";
            specHint = "推理强度→--effort；上下文→--context-window";
            permHint = "映射 --permission-mode（仅规划/自动编辑/跳过权限等），与工作模式独立";
            modeHint = "映射 --tool-mode（设置 CODEBUDDY_CODE_MODE_ENABLED 启用 PTC/极简）；需模型支持 code_mode，否则回退标准模式";
        } else if (agent == "kimi") {
            keyHint = "保存到插件数据目录（0600），生成隔离 Kimi 配置；不回显";
            basePlaceholder = "默认 https://api.moonshot.cn/v1";
            baseHint = "填写 Key/模型后生成隔离配置；空值恢复默认";
            modelHint = "运行时追加 --model <别名>；托管配置映射真实模型 ID";
            specHint = "写入 Kimi 配置 [thinking] effort（需 API Key）";
            permHint = "映射 -y/--yolo、--auto 或 --plan，与工作模式独立";
            modeHint = "";
        } else {
            keyHint = "保存到插件数据目录（0600），运行写 DEEPSEEK_API_KEY；不回显";
            basePlaceholder = "默认 https://api.deepseek.com/anthropic";
            baseHint = "运行写 DEEPSEEK_BASE_URL；空值恢复默认";
            modelHint = "写入 dsh --patch（dsh 没有 --model 参数）";
            specHint = "写入 dsh patch reasoningEffort（off/low/high/max）";
            permHint = "映射 DSH_PERMISSION_MODE（只读/工作区写/完全访问），与工作模式独立";
            modeHint = "映射 agent-preset-registry 默认预设：standard 33 工具直调 / ptc 仅 run_code / chat / minimal / cordis；续聊沿用会话记录的预设";
        }
        fields.push_back(json{
            {"key", "api_key"}, {"label", "API Key"}, {"type", "password"},
            {"placeholder", "已配置时留空保持原值；未配置时填写新的 Key"}, {"hint", keyHint}
        });
        fields.push_back(json{
            {"key", "base_url"}, {"label", "Base URL"},
            {"placeholder", basePlaceholder}, {"hint", baseHint}, {"send_empty", true}
        });
        json mopts = json::array();
        mopts.push_back(opt("__default__", "（使用 CLI 默认）"));
        for (const auto& o : modelOptions(agent)) mopts.push_back(o);
        fields.push_back(json{
            {"key", "model"}, {"label", "大模型"}, {"type", "select"},
            {"allow_create", true}, {"options", mopts},
            {"placeholder", "选择或输入模型 ID"}, {"hint", modelHint}
        });
        const json woptsAgent = modeOptions(agent);
        if (!woptsAgent.empty()) {
            json wopts = json::array();
            wopts.push_back(opt("__default__", "跟随默认（标准模式）"));
            for (const auto& o : woptsAgent) wopts.push_back(o);
            fields.push_back(json{
                {"key", "mode"}, {"label", "工作模式"}, {"type", "select"},
                {"options", wopts}, {"placeholder", "选择工作模式"}, {"hint", modeHint}
            });
        }
        if (agent == "codebuddy") {
            json eopts = json::array();
            eopts.push_back(opt("__default__", "（使用 CLI 默认）"));
            eopts.push_back(opt("minimal", "minimal（最快）"));
            eopts.push_back(opt("low", "low（低）"));
            eopts.push_back(opt("medium", "medium（中）"));
            eopts.push_back(opt("high", "high（高）"));
            eopts.push_back(opt("xhigh", "xhigh（很高）"));
            eopts.push_back(opt("max", "max（最高）"));
            fields.push_back(json{
                {"key", "reasoning_effort"}, {"label", "推理强度"}, {"type", "select"},
                {"options", eopts}, {"placeholder", "使用 CLI 默认"}, {"hint", specHint}
            });
            json copts = json::array();
            copts.push_back(opt("__default__", "（使用 CLI 默认）"));
            copts.push_back(opt("auto", "auto"));
            copts.push_back(opt("default", "default"));
            copts.push_back(opt("max", "max"));
            copts.push_back(opt("400k", "400k"));
            copts.push_back(opt("1m", "1m"));
            fields.push_back(json{
                {"key", "context_window"}, {"label", "上下文"}, {"type", "select"},
                {"allow_create", true}, {"options", copts},
                {"placeholder", "默认/auto/max 或 token 数（如 400000、1m）"},
                {"hint", "映射到 --context-window（可输入自定义 token 预算）"}
            });
        } else if (agent == "kimi") {
            json eopts = json::array();
            eopts.push_back(opt("__default__", "（使用 CLI 默认）"));
            eopts.push_back(opt("low", "low（低）"));
            eopts.push_back(opt("high", "high（高）"));
            eopts.push_back(opt("max", "max（最高）"));
            fields.push_back(json{
                {"key", "reasoning_effort"}, {"label", "模型规格"}, {"type", "select"},
                {"options", eopts}, {"placeholder", "使用 CLI 默认"}, {"hint", specHint}
            });
        } else {
            json eopts = json::array();
            eopts.push_back(opt("__default__", "（使用 CLI 默认）"));
            eopts.push_back(opt("off", "off（关闭思考）"));
            eopts.push_back(opt("low", "low（低）"));
            eopts.push_back(opt("high", "high（高）"));
            eopts.push_back(opt("max", "max（最高）"));
            fields.push_back(json{
                {"key", "reasoning_effort"}, {"label", "模型规格 / 推理强度"}, {"type", "select"},
                {"options", eopts}, {"placeholder", "使用 CLI 默认"}, {"hint", specHint}
            });
        }
        json popts = json::array({opt("__default__", "默认（跟随 CLI）")});
        for (const auto& item : permissionOptions(agent)) popts.push_back(item);
        fields.push_back(json{
            {"key", "permission_mode"}, {"label", "编程权限"}, {"type", "select"},
            {"options", popts}, {"placeholder", "选择权限"}, {"hint", permHint}
        });
        fields.push_back(json{
            {"key", "clear_api_key"}, {"label", "清除密钥"}, {"type", "switch"},
            {"default", false}, {"hint", "开启后清除已保存密钥（与新值同时提交以清除为准）"}
        });
        fields.push_back(json{
            {"key", "set_default"}, {"label", "设为默认"}, {"type", "switch"},
            {"default", false}, {"hint", "开启后 run 未指定 agent 时使用这个"}
        });
        return fields;
    };
    auto advancedFields = [&]() {
        json fields = json::array();
        fields.push_back(json{{"key", "command"}, {"label", "命令"},
            {"placeholder", "可执行文件名或绝对路径，如 codebuddy-code 或 /path/wrapper"}});
        fields.push_back(json{{"key", "args"}, {"label", "参数模板"}, {"type", "textarea"}, {"rows", 3},
            {"placeholder", "JSON 数组，如 [\"--print\",\"{prompt}\"]；或每行一个参数"}});
        fields.push_back(json{{"key", "model_args"}, {"label", "模型参数"}, {"type", "textarea"}, {"rows", 2},
            {"placeholder", "JSON 数组，如 [\"--model\",\"{model}\"]；模型为空时不追加"}});
        fields.push_back(json{{"key", "env"}, {"label", "环境变量"}, {"type", "textarea"}, {"rows", 3},
            {"placeholder", "每行 KEY=VALUE，如 PATH=/usr/local/lib/node_v24/bin:/usr/bin:/bin"}});
        fields.push_back(json{{"key", "workdir"}, {"label", "工作目录"}, {"placeholder", "可留空；必须是已存在的目录"}});
        fields.push_back(json{{"key", "timeout_ms"}, {"label", "超时(ms)"}, {"type", "number"},
            {"min", 500}, {"max", 115000}, {"placeholder", "500..115000，默认 60000"}});
        fields.push_back(json{{"key", "npm_package"}, {"label", "npm 包"},
            {"placeholder", "如 @tencent-ai/codebuddy-code；留空保持原值"},
            {"hint", "安装/更新时使用；内置预设已填好，可覆盖"}});
        fields.push_back(json{{"key", "npm_bin"}, {"label", "命令名"},
            {"placeholder", "如 codebuddy-code；留空保持原值"}});
        fields.push_back(json{{"key", "install_command"}, {"label", "安装命令"}, {"type", "textarea"}, {"rows", 2},
            {"placeholder", "可选；支持 {prefix} {version} {package} 占位，如 sh /opt/install.sh {prefix}"},
            {"hint", "填写后优先于 npm 安装；命令由管理员配置并直接执行"}});
        return fields;
    };

    auto resultMeta = [](bool for_run) {
        json m = json::array();
        if (for_run) {
            m.push_back(json{{"key", "agent"}, {"label", "Agent"}});
            m.push_back(json{{"key", "elapsed_ms"}, {"label", "耗时"}, {"format", "ms"}});
            m.push_back(json{{"key", "truncated"}, {"label", "已截断"}, {"format", "bool"}});
        } else {
            m.push_back(json{{"key", "agent"}, {"label", "Agent"}});
            m.push_back(json{{"key", "version"}, {"label", "版本"}});
            m.push_back(json{{"key", "elapsed_ms"}, {"label", "耗时"}, {"format", "ms"}});
        }
        return m;
    };

    json tabs = json::array();
    json overviewCards = json::array();
    json rtItems = json::array();
    rtItems.push_back(json{{"label", "Node 版本"}, {"key", "node_version"}, {"format", "mono"}});
    rtItems.push_back(json{{"label", "Node 路径"}, {"key", "node_path"}, {"format", "mono"}});
    rtItems.push_back(json{{"label", "npm 版本"}, {"key", "npm_version"}, {"format", "mono"}});
    rtItems.push_back(json{{"label", "npm 路径"}, {"key", "npm_path"}, {"format", "mono"}});
    rtItems.push_back(json{{"label", "默认 Agent"}, {"key", "default_agent"}, {"format", "mono"}});
    rtItems.push_back(json{{"label", "配置文件"}, {"key", "config_path"}, {"format", "mono"}});
    overviewCards.push_back(json{
        {"id", "runtime"}, {"type", "kv"}, {"title", "运行环境"},
        {"sub", "设备上当前安装的 Node / npm 版本与路径"}, {"span", 2},
        {"load", "runtime"}, {"columns", 2}, {"items", rtItems}
    });
    json probeCols = json::array();
    probeCols.push_back(json{{"key", "agent"}, {"label", "Agent"}, {"width", 100}});
    probeCols.push_back(json{{"key", "available"}, {"label", "可用"}, {"width", 70}, {"format", "bool"}});
    probeCols.push_back(json{{"key", "current_version"}, {"label", "当前版本"}, {"min_width", 120}});
    probeCols.push_back(json{{"key", "installed_version"}, {"label", "已安装版本"}, {"min_width", 110}});
    probeCols.push_back(json{{"key", "latest_version"}, {"label", "可升级版本"}, {"min_width", 110}});
    probeCols.push_back(json{{"key", "upgradable"}, {"label", "可升级"}, {"width", 80}, {"format", "bool"}});
    probeCols.push_back(json{{"key", "upgrade_note"}, {"label", "检测说明"}, {"min_width", 160}});
    probeCols.push_back(json{{"key", "managed"}, {"label", "托管"}, {"width", 68}, {"format", "bool"}});
    probeCols.push_back(json{{"key", "install_package"}, {"label", "安装包"}, {"min_width", 180}});
    overviewCards.push_back(json{
        {"id", "agent_versions"}, {"type", "table"}, {"title", "编程 Agent 版本"},
        {"sub", "各 Agent 当前版本、已安装版本与可升级版本（检查 npm registry 最新版本）"},
        {"span", 2}, {"load", "probe"}, {"load_params", json{{"check_updates", true}}},
        {"data_path", "items"}, {"empty", "没有配置任何 Agent"}, {"page_size", 10},
        {"columns", probeCols}
    });
    tabs.push_back(json{{"id", "overview"}, {"label", "总览"}, {"cards", overviewCards}});

    const char* names[] = {"codebuddy", "kimi", "deepseek", "custom"};
    for (const char* rawName : names) {
        std::string agent(rawName);
        std::string label = agentLabel(agent);
        json cards = json::array();
        json statusItems = json::array();
        statusItems.push_back(json{{"label", "Agent"}, {"key", "agent"}, {"format", "mono"}});
        statusItems.push_back(json{{"label", "状态"}, {"key", "available"}, {"format", "bool"}});
        statusItems.push_back(json{{"label", "当前版本"}, {"key", "current_version"}, {"format", "mono"}});
        statusItems.push_back(json{{"label", "已安装版本"}, {"key", "installed_version"}, {"format", "mono"}});
        statusItems.push_back(json{{"label", "可升级版本"}, {"key", "latest_version"}, {"format", "mono"}});
        statusItems.push_back(json{{"label", "可升级"}, {"key", "upgradable"}, {"format", "bool"}});
        statusItems.push_back(json{{"label", "Node 版本"}, {"key", "node_version"}, {"format", "mono"}});
        statusItems.push_back(json{{"label", "检查说明"}, {"key", "upgrade_note"}});
        statusItems.push_back(json{{"label", "托管安装"}, {"key", "managed"}, {"format", "bool"}});
        statusItems.push_back(json{{"label", "命令"}, {"key", "command"}, {"format", "mono"}});
        statusItems.push_back(json{{"label", "解析路径"}, {"key", "resolved"}, {"format", "mono"}});
        statusItems.push_back(json{{"label", "安装包"}, {"key", "install_package"}, {"format", "mono"}});
        cards.push_back(json{
            {"id", "status_" + agent}, {"type", "kv"}, {"title", "版本与状态"},
            {"sub", "当前版本、可升级版本、Node 与托管状态"}, {"span", 2},
            {"load", "agent_status"},
            {"load_params", json{{"agent", agent}, {"check_updates", true}}},
            {"columns", 2}, {"items", statusItems}
        });

        json installFields = json::array();
        installFields.push_back(json{{"key", "version"}, {"label", "版本"},
            {"placeholder", "留空安装最新版本，如 1.2.3"}});
        cards.push_back(json{
            {"id", "install_" + agent}, {"type", "form"}, {"title", "安装 " + agent},
            {"sub", "把 " + label + " 安装到插件托管目录（无需 root）；安装完成后状态与版本自动刷新"},
            {"span", 2}, {"write", true}, {"submit", "install"}, {"submit_text", "安装"},
            {"confirm", "确定在设备上安装 " + label + " 吗？会按配置的安装方式写入插件数据目录。"},
            {"show_result", true}, {"result_title", "安装结果"}, {"result_path", "text"},
            {"result_meta", resultMeta(false)}, {"params", json{{"agent", agent}}},
            {"fields", installFields}
        });

        json updateFields = json::array();
        updateFields.push_back(json{{"key", "version"}, {"label", "版本"},
            {"placeholder", "留空更新到最新版本，也可指定版本"}});
        cards.push_back(json{
            {"id", "update_" + agent}, {"type", "form"}, {"title", "更新 " + agent},
            {"sub", "重新下载并替换托管目录中的命令，保留参数/模型/环境变量配置"},
            {"span", 2}, {"write", true}, {"submit", "update"}, {"submit_text", "更新"},
            {"confirm", "确定更新 " + label + " 吗？会重新安装并替换托管目录中的文件。"},
            {"show_result", true}, {"result_title", "更新结果"}, {"result_path", "text"},
            {"result_meta", resultMeta(false)}, {"params", json{{"agent", agent}}},
            {"fields", updateFields}
        });

        if (agent == "custom") {
            json fields = advancedFields();
            fields.push_back(json{{"key", "model"}, {"label", "默认模型"}, {"placeholder", "可留空"}});
            fields.push_back(json{{"key", "set_default"}, {"label", "设为默认"}, {"type", "switch"},
                {"default", false}, {"hint", "开启后 run 未指定 agent 时使用这个"}});
            cards.push_back(json{
                {"id", "config_" + agent}, {"type", "form"}, {"title", "配置 " + agent},
                {"sub", "自定义包装器：命令、参数、环境变量完全由管理员配置；保存到 config.json（0600），未填字段保持原值"},
                {"span", 2}, {"write", true}, {"submit", "config_set"}, {"submit_text", "保存配置"},
                {"show_result", true}, {"result_title", "保存结果"}, {"result_path", "text"},
                {"params", json{{"agent", agent}}}, {"fields", fields}
            });
        } else {
            // 非 custom Agent 统一为会话式工作台（harness_chat）：左侧最近 100 个历史会话、
            // 中间消息流、底部输入与模型/规格/权限选择，模型配置收进右上角抽屉。
            json efforts = json::array();
            const json perms = permissionOptions(agent);
            if (agent == "codebuddy") {
                efforts.push_back(opt("minimal", "minimal（最快）"));
                efforts.push_back(opt("low", "low（低）"));
                efforts.push_back(opt("medium", "medium（中）"));
                efforts.push_back(opt("high", "high（高）"));
                efforts.push_back(opt("xhigh", "xhigh（很高）"));
                efforts.push_back(opt("max", "max（最高）"));
            } else if (agent == "kimi") {
                efforts.push_back(opt("low", "low（低）"));
                efforts.push_back(opt("high", "high（高）"));
                efforts.push_back(opt("max", "max（最高）"));
            } else {
                efforts.push_back(opt("off", "off（关闭思考）"));
                efforts.push_back(opt("low", "low（低）"));
                efforts.push_back(opt("high", "high（高）"));
                efforts.push_back(opt("max", "max（最高）"));
            }
            std::string product = agent == "codebuddy" ? "CodeBuddy Code"
                                : (agent == "kimi" ? "Kimi Code" : "DeepSeek Harness");
            std::string brandTag = agent == "deepseek" ? "HARNESS" : "CODE";
            std::string wsLabel = agent == "codebuddy" ? "codebuddy-code"
                                : (agent == "kimi" ? "kimi-code" : "deepseek-harness");
            cards.push_back(json{
                {"id", "chat_" + agent}, {"type", "harness_chat"}, {"title", product + " 会话"},
                {"sub", "会话式配置与编程：左侧记录最近 100 个历史会话，点击切换并继续工作；新会话直接发送，配置在右上角设置"},
                {"span", 2}, {"write", true},
                {"load", "sessions"}, {"load_params", json{{"agent", agent}, {"limit", 100}}},
                {"params", json{{"agent", agent}}},
                {"run_op", "run"}, {"get_op", "session_get"},
                {"config_get_op", "config_get"}, {"config_set_op", "config_set"},
                {"config_fields", configFieldsFor(agent)},
                {"models", modelOptions(agent)},
                {"efforts", efforts}, {"permissions", perms}, {"modes", modeOptions(agent)},
                {"brand", agent}, {"brand_tag", brandTag}, {"product_name", product},
                {"workspace_label", wsLabel},
                {"placeholder", "描述你想让 " + product + " 做什么；Enter 发送，Shift + Enter 换行"},
                {"thinking_text", product + " 正在工作…"},
                {"empty_title", "探索未至之境"},
                {"empty_lead_new", "在下方输入开始新的 " + product + " 会话；左侧记录最近 100 个历史会话，点击即可切换继续工作。"},
                {"empty_lead_cont", "直接输入继续这个历史会话，或从左侧切换其它会话。"}
            });
            cards.push_back(json{
                {"id", "adv_" + agent}, {"type", "form"}, {"title", "命令与运行参数"},
                {"sub", "一般无需修改；未填字段保持原值，env 只显示键名不回显值"},
                {"span", 2}, {"write", true}, {"submit", "config_set"}, {"submit_text", "保存高级配置"},
                {"show_result", true}, {"result_title", "保存结果"}, {"result_path", "text"},
                {"params", json{{"agent", agent}}},
                {"fields", advancedFields()}
            });
        }

        if (agent == "custom") {
            json runFields = json::array();
            runFields.push_back(json{{"key", "prompt"}, {"label", "提示词"}, {"type", "textarea"},
                {"rows", 5}, {"required", true}, {"placeholder", "要让编程 Agent 做什么"}});
            if (agent == "custom") {
                runFields.push_back(json{{"key", "model"}, {"label", "模型"},
                    {"placeholder", "留空用配置默认/CLI 默认模型"}});
            } else {
                json ropts = modelOptions(agent);
                runFields.push_back(json{{"key", "model"}, {"label", "模型"}, {"type", "select"},
                    {"allow_create", true}, {"options", ropts},
                    {"placeholder", "留空用配置默认/CLI 默认模型"}});
            }
            runFields.push_back(json{{"key", "timeout_ms"}, {"label", "超时(ms)"}, {"type", "number"},
                {"min", 500}, {"max", 115000}, {"placeholder", "留空用配置默认（60000）"}});
            cards.push_back(json{
                {"id", "run_" + agent}, {"type", "form"}, {"title", "测试 " + agent},
                {"sub", "在设备上启动编程 CLI，输出解析为文本；AI 助手调用时同样走 run 操作"},
                {"span", 2}, {"write", true}, {"submit", "run"}, {"submit_text", "执行测试"},
                {"confirm", "确定在设备上启动 " + label + " 吗？"},
                {"show_result", true}, {"result_title", "执行结果"}, {"result_path", "text"},
                {"result_meta", resultMeta(true)}, {"params", json{{"agent", agent}}},
                {"fields", runFields}
            });
        }

        json cfgCols = json::array();
        cfgCols.push_back(json{{"key", "model"}, {"label", "模型"}, {"min_width", 120}});
        cfgCols.push_back(json{{"key", "api_key_status"}, {"label", "API Key"}, {"width", 88}});
        cfgCols.push_back(json{{"key", "base_url"}, {"label", "Base URL"}, {"min_width", 150}});
        cfgCols.push_back(json{{"key", "reasoning_effort"}, {"label", "规格/强度"}, {"width", 96}});
        cfgCols.push_back(json{{"key", "context_window"}, {"label", "上下文窗口"}, {"width", 100}});
        cfgCols.push_back(json{{"key", "mode"}, {"label", "工作模式"}, {"min_width", 120}});
        cfgCols.push_back(json{{"key", "permission_mode"}, {"label", "权限"}, {"min_width", 110}});
        cfgCols.push_back(json{{"key", "command"}, {"label", "命令"}, {"min_width", 170}});
        cfgCols.push_back(json{{"key", "installed_version"}, {"label", "已安装版本"}, {"min_width", 110}});
        cfgCols.push_back(json{{"key", "managed"}, {"label", "托管"}, {"width", 68}, {"format", "bool"}});
        cfgCols.push_back(json{{"key", "env_keys"}, {"label", "环境变量键"}, {"min_width", 130}});
        cfgCols.push_back(json{{"key", "default"}, {"label", "默认"}, {"width", 72}, {"format", "bool"}});
        cards.push_back(json{
            {"id", "config_view_" + agent}, {"type", "table"}, {"title", "当前配置"},
            {"sub", "API Key 只显示状态不回显值；env 只显示键名；保存配置后自动刷新"}, {"span", 2},
            {"load", "config_get"}, {"load_params", json{{"agent", agent}}},
            {"data_path", "items"}, {"empty", "没有配置"},
            {"columns", cfgCols}
        });
        // 每个 Agent 页签内再用二级 el-tabs 组织：会话 / 版本与状态 / 安装 / 更新 / 高级配置。
        // custom 没有会话历史：测试表单归「会话」，包装器配置与当前配置表归「高级配置」。
        json secChat = json::array(), secStatus = json::array(), secInstall = json::array();
        json secUpdate = json::array(), secAdvanced = json::array();
        for (auto& c : cards) {
            std::string id = c.value("id", std::string());
            if (id.rfind("chat_", 0) == 0 || id.rfind("run_", 0) == 0) secChat.push_back(c);
            else if (id.rfind("status_", 0) == 0) secStatus.push_back(c);
            else if (id.rfind("install_", 0) == 0) secInstall.push_back(c);
            else if (id.rfind("update_", 0) == 0) secUpdate.push_back(c);
            else secAdvanced.push_back(c);
        }
        json secTabs = json::array();
        secTabs.push_back(json{{"id", "chat"}, {"label", "会话"}, {"cards", secChat}});
        secTabs.push_back(json{{"id", "status"}, {"label", "版本与状态"}, {"cards", secStatus}});
        secTabs.push_back(json{{"id", "install"}, {"label", "安装"}, {"cards", secInstall}});
        secTabs.push_back(json{{"id", "update"}, {"label", "更新"}, {"cards", secUpdate}});
        secTabs.push_back(json{{"id", "advanced"}, {"label", "高级配置"}, {"cards", secAdvanced}});
        json sectionsCard = json{
            {"id", "sections_" + agent}, {"type", "tabs"}, {"span", 2}, {"tabs", secTabs}
        };
        tabs.push_back(json{{"id", agent}, {"label", agent}, {"cards", json::array({sectionsCard})}});
    }

    json tabsCard = json{
        {"id", "agent_tabs"}, {"type", "tabs"}, {"title", "编程 Agent"},
        {"sub", "按 Agent 分页；每页内用二级页签组织会话 / 版本与状态 / 安装 / 更新 / 高级配置；「总览」查看 Node 版本、各 Agent 版本与可升级版本"},
        {"span", 2}, {"tabs", tabs}
    };
    json root;
    root["schema_version"] = 6;
    root["order"] = 165;
    root["category"] = "运维";
    root["title"] = "编程 Agent";
    json nav = json::array();
    json group;
    group["id"] = "coding-agent";
    group["label"] = "编程 Agent";
    group["cards"] = json::array({tabsCard});
    nav.push_back(group);
    root["nav"] = nav;
    return root.dump(-1, ' ', false);
}

std::string trimCopy(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

long long nowMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void sanitizeUtf8(std::string& s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        int n = 0;
        if (c < 0x80) n = 1;
        else if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        else {
            out.push_back('?');
            ++i;
            continue;
        }
        if (i + (size_t)n > s.size()) {
            out.push_back('?');
            ++i;
            continue;
        }
        bool ok = true;
        for (int k = 1; k < n; ++k) {
            if (((unsigned char)s[i + k] & 0xC0) != 0x80) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            out.push_back('?');
            ++i;
            continue;
        }
        out.append(s, i, (size_t)n);
        i += (size_t)n;
    }
    s.swap(out);
}

std::string clampUtf8(std::string s, size_t max_bytes) {
    sanitizeUtf8(s);
    if (s.size() <= max_bytes) return s;
    size_t n = max_bytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
    s.resize(n);
    s += "…";
    return s;
}

std::string stripAnsi(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] != '\x1b') {
            out.push_back(s[i++]);
            continue;
        }
        if (i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
            if (i < s.size()) ++i;
            continue;
        }
        if (i + 1 < s.size() && s[i + 1] == ']') {
            i += 2;
            while (i < s.size() && s[i] != '\a' &&
                   !(s[i] == '\x1b' && i + 1 < s.size() && s[i + 1] == '\\'))
                ++i;
            if (i < s.size()) {
                if (s[i] == '\x1b' && i + 1 < s.size()) i += 2;
                else ++i;
            }
            continue;
        }
        ++i;
    }
    return out;
}

std::string firstLine(const std::string& raw, size_t max_bytes) {
    std::string s = stripAnsi(raw);
    size_t nl = s.find('\n');
    if (nl != std::string::npos) s = s.substr(0, nl);
    return clampUtf8(trimCopy(s), max_bytes);
}

void replaceAll(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

json failJson(std::string msg) {
    if (msg.empty()) msg = "插件执行失败";
    sanitizeUtf8(msg);
    return json{{"ok", false}, {"error", msg}};
}

json okJson(const json& data) {
    return json{{"ok", true}, {"data", data}};
}

bool optStr(const json& j, const char* k, std::string& out, bool& has, std::string& err) {
    has = false;
    auto it = j.find(k);
    if (it == j.end()) return true;
    if (!it->is_string()) {
        err = std::string("参数 ") + k + " 必须是字符串";
        return false;
    }
    out = it->get<std::string>();
    has = true;
    return true;
}

bool optInt(const json& j, const char* k, long long& out, bool& has, std::string& err) {
    has = false;
    auto it = j.find(k);
    if (it == j.end()) return true;
    if (it->is_number_integer()) {
        out = it->get<long long>();
    } else if (it->is_number_unsigned()) {
        out = (long long)it->get<unsigned long long>();
    } else if (it->is_number_float()) {
        out = (long long)it->get<double>();
    } else {
        err = std::string("参数 ") + k + " 必须是数字";
        return false;
    }
    has = true;
    return true;
}

bool controlFree(const std::string& s) {
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f) return false;
    return true;
}

bool agentNameOk(const std::string& s) {
    if (s.empty() || s.size() > 32) return false;
    for (char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

bool envKeyOk(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
                  (i > 0 && c >= '0' && c <= '9');
        if (!ok) return false;
    }
    return true;
}

bool envValueOk(const std::string& s) {
    if (s.size() > 2048) return false;
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f) return false;
    return true;
}

struct AgentCfg {
    std::string command;
    std::vector<std::string> args;
    std::vector<std::string> model_args;
    std::string model;
    std::map<std::string, std::string> env;
    std::string workdir;
    int timeout_ms = kDefaultTimeoutMs;
    // 模型配置（供界面按 API Key / 模型 / 规格 / 权限选择；存 config.json 0600）
    std::string api_key;         // 敏感：config_get 只返回是否已配置与末位提示
    std::string base_url;
    std::string reasoning_effort; // codebuddy --effort / kimi thinking.effort / dsh reasoningEffort
    std::string context_window;   // codebuddy --context-window
    std::string mode;             // 工作模式：codebuddy --tool-mode / dsh agent-preset-registry 默认预设
    std::string permission_mode;  // 执行权限：codebuddy --permission-mode / kimi -y|--auto|--plan / dsh DSH_PERMISSION_MODE
    // 安装/更新元数据（schema=2，可选）：npm 包或管理员自定义安装命令
    std::string npm_package;
    std::string npm_bin;
    std::string install_command;
    bool managed = false;
    std::string installed_version;
    std::string installed_path;
    long long installed_at = 0;
};

struct Config {
    std::string default_agent = "codebuddy";
    size_t max_output_bytes = kDefaultMaxOutputBytes;
    std::map<std::string, AgentCfg> agents;
};

Config defaultConfig() {
    Config c;
    {
        AgentCfg a;
        a.command = "codebuddy-code";
        // 默认启用工具能力；权限由 permission_mode（--permission-mode / 默认不追加）控制；
        // 运行时会归一为 --output-format json 并保留会话记录（--no-session-persistence 已移除）。
        a.args = {"--print", "--output-format", "json", "{prompt}"};
        a.model_args = {"--model", "{model}"};
        a.npm_package = "@tencent-ai/codebuddy-code";
        a.npm_bin = "codebuddy-code";
        c.agents["codebuddy"] = a;
    }
    {
        AgentCfg a;
        a.command = "kimi";
        a.args = {"{extra}", "--output-format", "stream-json", "--prompt", "{prompt}"};
        a.model_args = {"--model", "{model}"};
        a.npm_package = "@moonshot-ai/kimi-code";
        a.npm_bin = "kimi";
        c.agents["kimi"] = a;
    }
    {
        AgentCfg a;
        a.command = "dsh";
        // dsh 用 profile + task 调用；模型/规格走 --patch 文件，不再用 --model 参数
        a.args = {"--profile", "headless", "{prompt}"};
        a.npm_package = "@deepseek-ai/dsh";
        a.npm_bin = "dsh";
        c.agents["deepseek"] = a;
    }
    {
        AgentCfg a;
        a.command = "";
        a.args = {"-p", "{prompt}"};
        a.model_args = {"--model", "{model}"};
        c.agents["custom"] = a;
    }
    return c;
}

// 常见别名归一：用户可能直接说 codebuddy-code / deepseek-harness / dsh
std::string canonAgentName(const std::string& raw) {
    std::string s = trimCopy(raw);
    if (s == "codebuddy-code") return "codebuddy";
    if (s == "deepseek-harness" || s == "dsh") return "deepseek";
    return s;
}

std::string managedPrefix(const std::string& agent) {
    if (g_data_dir.empty()) return std::string();
    return g_data_dir + "/agents/" + agent;
}

std::string managedBinPath(const std::string& agent, const AgentCfg& a) {
    std::string prefix = managedPrefix(agent);
    if (prefix.empty()) return std::string();
    std::string bin = trimCopy(a.npm_bin);
    if (bin.empty()) {
        std::string cmd = trimCopy(a.command);
        size_t slash = cmd.find_last_of('/');
        bin = slash == std::string::npos ? cmd : cmd.substr(slash + 1);
    }
    if (bin.empty() || bin.find('/') != std::string::npos || bin.find("..") != std::string::npos)
        return std::string();
    return prefix + "/node_modules/.bin/" + bin;
}

std::string configPath() {
    return g_data_dir.empty() ? std::string() : g_data_dir + "/config.json";
}

bool ensureDirs(const std::string& dir) {
    if (dir.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (dir[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= dir.size()) {
        size_t e = dir.find('/', i);
        std::string part = dir.substr(i, e == std::string::npos ? std::string::npos : e - i);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '/') cur += "/";
            cur += part;
            if (mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) return false;
        }
        if (e == std::string::npos) break;
        i = e + 1;
    }
    return true;
}

bool parseArgArray(const json& arr, std::vector<std::string>& out, std::string& err) {
    if (!arr.is_array()) {
        err = "args 必须是数组";
        return false;
    }
    if (arr.size() > 64) {
        err = "参数过多（最多 64 个）";
        return false;
    }
    std::vector<std::string> vec;
    size_t total = 0;
    for (const auto& it : arr) {
        if (!it.is_string()) {
            err = "参数必须是字符串";
            return false;
        }
        std::string s = it.get<std::string>();
        if (s.size() > 4096) {
            err = "单个参数过长";
            return false;
        }
        if (s.find('\0') != std::string::npos) {
            err = "参数不能包含 NUL";
            return false;
        }
        total += s.size();
        if (total > 16384) {
            err = "参数总长度过长";
            return false;
        }
        vec.push_back(std::move(s));
    }
    out = std::move(vec);
    return true;
}

bool parseArgsValue(const json& v, std::vector<std::string>& out, std::string& err) {
    if (v.is_array()) return parseArgArray(v, out, err);
    if (!v.is_string()) {
        err = "args 必须是 JSON 数组字符串或按行文本";
        return false;
    }
    std::string s = trimCopy(v.get<std::string>());
    if (s.empty()) {
        out.clear();
        return true;
    }
    if (s[0] == '[') {
        json arr = json::parse(s, nullptr, false);
        if (arr.is_discarded()) {
            err = "args JSON 解析失败";
            return false;
        }
        return parseArgArray(arr, out, err);
    }
    std::vector<std::string> vec;
    size_t total = 0;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t nl = s.find('\n', pos);
        std::string line = s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        line = trimCopy(line);
        if (!line.empty()) {
            if (line.size() > 4096) {
                err = "单个参数过长";
                return false;
            }
            total += line.size();
            if (total > 16384 || vec.size() >= 64) {
                err = "参数过多或总长度过长";
                return false;
            }
            vec.push_back(line);
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    out = std::move(vec);
    return true;
}

bool parseEnvValue(const json& v, std::map<std::string, std::string>& out, std::string& err) {
    std::map<std::string, std::string> m;
    size_t total = 0;
    auto add = [&](const std::string& k, const std::string& val) -> bool {
        if (!envKeyOk(k)) {
            err = "环境变量名不合法: " + k;
            return false;
        }
        if (!envValueOk(val)) {
            err = "环境变量值不合法或过长: " + k;
            return false;
        }
        total += k.size() + val.size();
        if (total > 8192 || m.size() >= 64) {
            err = "环境变量过多或总长度过长";
            return false;
        }
        m[k] = val;
        return true;
    };
    if (v.is_object()) {
        for (auto it = v.begin(); it != v.end(); ++it) {
            if (!it.value().is_string()) {
                err = "环境变量值必须是字符串: " + it.key();
                return false;
            }
            if (!add(it.key(), it.value().get<std::string>())) return false;
        }
        out = std::move(m);
        return true;
    }
    if (!v.is_string()) {
        err = "env 必须是对象或按行 KEY=VALUE";
        return false;
    }
    std::string s = v.get<std::string>();
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t nl = s.find('\n', pos);
        std::string line = s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = trimCopy(line);
        if (!t.empty()) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) {
                err = "环境变量行缺少 '=': " + clampUtf8(t, 80);
                return false;
            }
            std::string k = trimCopy(line.substr(0, eq));
            std::string val = line.substr(eq + 1);
            val = trimCopy(val);
            if (!add(k, val)) return false;
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    out = std::move(m);
    return true;
}

bool parseAgentCfg(const json& j, AgentCfg& a, std::string& err) {
    if (!j.is_object()) {
        err = "Agent 配置必须是对象";
        return false;
    }
    if (j.contains("command")) {
        if (!j["command"].is_string()) {
            err = "command 必须是字符串";
            return false;
        }
        std::string cmd = trimCopy(j["command"].get<std::string>());
        if (cmd.size() > 300 || !controlFree(cmd)) {
            err = "command 过长或包含控制字符";
            return false;
        }
        a.command = cmd;
    }
    if (j.contains("args") && !parseArgArray(j["args"], a.args, err)) return false;
    if (j.contains("model_args") && !parseArgArray(j["model_args"], a.model_args, err)) return false;
    if (j.contains("model")) {
        if (!j["model"].is_string()) {
            err = "model 必须是字符串";
            return false;
        }
        std::string m = trimCopy(j["model"].get<std::string>());
        if (m.size() > 128 || !controlFree(m)) {
            err = "model 过长或包含控制字符";
            return false;
        }
        a.model = m;
    }
    if (j.contains("env") && !parseEnvValue(j["env"], a.env, err)) return false;
    if (j.contains("workdir")) {
        if (!j["workdir"].is_string()) {
            err = "workdir 必须是字符串";
            return false;
        }
        std::string w = trimCopy(j["workdir"].get<std::string>());
        if (w.size() > 300 || !controlFree(w)) {
            err = "workdir 过长或包含控制字符";
            return false;
        }
        a.workdir = w;
    }
    if (j.contains("timeout_ms")) {
        long long v = 0;
        bool has = false;
        std::string e;
        if (!optInt(j, "timeout_ms", v, has, e) || !has) {
            err = "timeout_ms 必须是数字";
            return false;
        }
        if (v < 500) v = 500;
        if (v > kMaxTimeoutMs) v = kMaxTimeoutMs;
        a.timeout_ms = (int)v;
    }
    auto parseStr = [&](const char* k, std::string& dst, size_t maxlen, bool allowControl) -> bool {
        if (!j.contains(k)) return true;
        if (!j[k].is_string()) {
            err = std::string(k) + " 必须是字符串";
            return false;
        }
        std::string v = trimCopy(j[k].get<std::string>());
        if (v.size() > maxlen || (!allowControl && !controlFree(v))) {
            err = std::string(k) + " 过长或包含控制字符";
            return false;
        }
        dst = v;
        return true;
    };
    if (!parseStr("npm_package", a.npm_package, 200, false)) return false;
    if (!parseStr("npm_bin", a.npm_bin, 100, false)) return false;
    if (!parseStr("install_command", a.install_command, 1000, false)) return false;
    if (!parseStr("api_key", a.api_key, 512, false)) return false;
    if (!parseStr("base_url", a.base_url, 300, false)) return false;
    if (!parseStr("reasoning_effort", a.reasoning_effort, 32, false)) return false;
    if (!parseStr("context_window", a.context_window, 32, false)) return false;
    if (!parseStr("mode", a.mode, 40, false)) return false;
    if (!parseStr("permission_mode", a.permission_mode, 40, false)) return false;
    if (j.contains("managed") && j["managed"].is_boolean()) a.managed = j["managed"].get<bool>();
    if (!parseStr("installed_version", a.installed_version, 120, false)) return false;
    if (!parseStr("installed_path", a.installed_path, 300, false)) return false;
    if (j.contains("installed_at") && j["installed_at"].is_number()) {
        a.installed_at = (long long)j["installed_at"].get<double>();
    }
    return true;
}

bool loadConfigLocked(Config& cfg, std::string& err) {
    cfg = defaultConfig();
    err.clear();
    std::string path = configPath();
    if (path.empty()) return true;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        if (errno == ENOENT) return true;
        err = std::string("读取配置失败: ") + strerror(errno);
        return false;
    }
    std::string text;
    char buf[4096];
    while (text.size() <= 1024 * 1024) {
        size_t n = fread(buf, 1, sizeof buf, f);
        if (n == 0) break;
        text.append(buf, n);
    }
    fclose(f);
    if (text.size() > 1024 * 1024) {
        err = "配置文件过大";
        return false;
    }
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        err = "配置文件格式错误";
        return false;
    }
    if (j.contains("max_output_bytes") && j["max_output_bytes"].is_number_integer()) {
        long long v = j["max_output_bytes"].get<long long>();
        if (v < 512) v = 512;
        if (v > (long long)kMaxOutputBytes) v = (long long)kMaxOutputBytes;
        cfg.max_output_bytes = (size_t)v;
    }
    long long schema = 0;
    if (j.contains("schema") && j["schema"].is_number()) schema = j["schema"].get<long long>();
    if (j.contains("agents") && j["agents"].is_object()) {
        for (auto it = j["agents"].begin(); it != j["agents"].end(); ++it) {
            std::string name = it.key();
            if (!agentNameOk(name)) {
                err = "Agent 名称不合法: " + clampUtf8(name, 40);
                return false;
            }
            AgentCfg a;
            auto ex = cfg.agents.find(name);
            if (ex != cfg.agents.end()) {
                a = ex->second;
            } else {
                a.args = {"-p", "{prompt}"};
                a.model_args = {"--model", "{model}"};
            }
            if (!parseAgentCfg(it.value(), a, err)) return false;
            if (schema < 3) {
                // v2 -> v3：老预设迁移到新 CLI 参数（只改仍是老默认值的配置，不动用户自定义）
                if (name == "deepseek" &&
                    a.args == std::vector<std::string>{"-p", "{prompt}"}) {
                    a.args = {"--profile", "headless", "{prompt}"};
                    if (a.model_args == std::vector<std::string>{"--model", "{model}"})
                        a.model_args.clear();
                }
                if (name == "codebuddy" &&
                    a.args == std::vector<std::string>{"--print", "--output-format", "text", "--tools", "",
                                                       "--no-session-persistence", "--max-turns", "1",
                                                       "{prompt}"}) {
                    a.args = {"--print", "--output-format", "text",
                              "--no-session-persistence", "{prompt}"};
                }
            }
            cfg.agents[name] = a;
        }
    }
    if (j.contains("default_agent") && j["default_agent"].is_string()) {
        std::string da = trimCopy(j["default_agent"].get<std::string>());
        if (agentNameOk(da) && cfg.agents.count(da)) cfg.default_agent = da;
    }
    if (cfg.agents.find(cfg.default_agent) == cfg.agents.end() && !cfg.agents.empty())
        cfg.default_agent = cfg.agents.begin()->first;
    return true;
}

bool writeFileAtomic(const std::string& path, const std::string& data, std::string& err) {
    size_t slash = path.find_last_of('/');
    std::string dir = slash == std::string::npos ? std::string(".") : path.substr(0, slash);
    if (!ensureDirs(dir)) {
        err = "无法创建插件数据目录";
        return false;
    }
    std::string tmp = path + ".tmp." + std::to_string(getpid());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        err = std::string("无法写入配置: ") + strerror(errno);
        return false;
    }
    size_t off = 0;
    bool ok = true;
    while (off < data.size()) {
        ssize_t n = write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0) ok = false;
    if (!ok) {
        unlink(tmp.c_str());
        err = "写入配置失败";
        return false;
    }
    chmod(tmp.c_str(), 0600);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        err = std::string("替换配置失败: ") + strerror(errno);
        return false;
    }
    return true;
}

bool saveConfigLocked(const Config& cfg, std::string& err) {
    std::string path = configPath();
    if (path.empty()) {
        err = "插件数据目录未初始化";
        return false;
    }
    json j;
    j["schema"] = 3;
    j["default_agent"] = cfg.default_agent;
    j["max_output_bytes"] = (int)cfg.max_output_bytes;
    json agents = json::object();
    for (const auto& kv : cfg.agents) {
        const AgentCfg& a = kv.second;
        json x;
        x["command"] = a.command;
        x["args"] = a.args;
        x["model_args"] = a.model_args;
        x["model"] = a.model;
        json env = json::object();
        for (const auto& e : a.env) env[e.first] = e.second;
        x["env"] = env;
        x["workdir"] = a.workdir;
        x["timeout_ms"] = a.timeout_ms;
        if (!a.npm_package.empty()) x["npm_package"] = a.npm_package;
        if (!a.npm_bin.empty()) x["npm_bin"] = a.npm_bin;
        if (!a.install_command.empty()) x["install_command"] = a.install_command;
        if (!a.api_key.empty()) x["api_key"] = a.api_key;
        if (!a.base_url.empty()) x["base_url"] = a.base_url;
        if (!a.reasoning_effort.empty()) x["reasoning_effort"] = a.reasoning_effort;
        if (!a.context_window.empty()) x["context_window"] = a.context_window;
        if (!a.mode.empty()) x["mode"] = a.mode;
        if (!a.permission_mode.empty()) x["permission_mode"] = a.permission_mode;
        x["managed"] = a.managed;
        if (!a.installed_version.empty()) x["installed_version"] = a.installed_version;
        if (!a.installed_path.empty()) x["installed_path"] = a.installed_path;
        if (a.installed_at > 0) x["installed_at"] = a.installed_at;
        agents[kv.first] = x;
    }
    j["agents"] = agents;
    return writeFileAtomic(path, j.dump(2) + "\n", err);
}

// ---- 模型配置（API Key / 模型 / 规格 / 权限）运行辅助 ----
bool inStrList(const std::string& v, std::initializer_list<const char*> xs) {
    for (const char* x : xs) {
        if (v == x) return true;
    }
    return false;
}

void agentKeyVars(const std::string& agent, std::string& keyVar, std::string& baseVar) {
    keyVar.clear();
    baseVar.clear();
    if (agent == "codebuddy") {
        keyVar = "CODEBUDDY_API_KEY";
        baseVar = "CODEBUDDY_BASE_URL";
    } else if (agent == "kimi") {
        keyVar = "KIMI_API_KEY";
        baseVar = "KIMI_BASE_URL";
    } else if (agent == "deepseek") {
        keyVar = "DEEPSEEK_API_KEY";
        baseVar = "DEEPSEEK_BASE_URL";
    }
}

std::string agentEffectiveKey(const std::string& agent, const AgentCfg& a) {
    if (!a.api_key.empty()) return a.api_key;
    std::string keyVar, baseVar;
    agentKeyVars(agent, keyVar, baseVar);
    if (!keyVar.empty()) {
        auto it = a.env.find(keyVar);
        if (it != a.env.end()) return it->second;
    }
    return std::string();
}

std::string agentEffectiveBaseUrl(const std::string& agent, const AgentCfg& a) {
    if (!a.base_url.empty()) return a.base_url;
    std::string keyVar, baseVar;
    agentKeyVars(agent, keyVar, baseVar);
    if (!baseVar.empty()) {
        auto it = a.env.find(baseVar);
        if (it != a.env.end()) return it->second;
    }
    return std::string();
}

bool validBaseUrlValue(const std::string& v) {
    if (v.empty() || v.size() > 300) return false;
    if (!controlFree(v)) return false;
    bool ok = v.compare(0, 7, "http://") == 0 || v.compare(0, 8, "https://") == 0;
    if (!ok) return false;
    for (unsigned char c : v) {
        if (c <= 0x20) return false;
    }
    return true;
}

bool validEffortValue(const std::string& agent, const std::string& v) {
    if (agent == "codebuddy") return inStrList(v, {"minimal", "low", "medium", "high", "xhigh", "max"});
    if (agent == "kimi") return inStrList(v, {"low", "high", "max"});
    if (agent == "deepseek") return inStrList(v, {"off", "low", "high", "max"});
    return v.size() <= 32 && controlFree(v);
}

bool validModeValue(const std::string& agent, const std::string& v) {
    const json options = modeOptions(agent);
    return !options.empty() && !v.empty() && v.size() <= 40 && controlFree(v) && [&]() {
        for (const auto& item : options)
            if (item["value"] == v) return true;
        return false;
    }();
}

bool validPermissionValue(const std::string& agent, const std::string& v) {
    const json options = permissionOptions(agent);
    if (options.empty()) return v.size() <= 40 && controlFree(v);
    for (const auto& item : options) {
        if (item["value"] == v) return true;
    }
    return false;
}

bool validContextWindowValue(const std::string& v) {
    if (v == "auto" || v == "default" || v == "max") return true;
    if (v.empty() || v.size() > 16) return false;
    size_t end = v.size();
    char last = v.back();
    if (last == 'k' || last == 'K' || last == 'm' || last == 'M') end = v.size() - 1;
    if (end == 0) return false;
    for (size_t i = 0; i < end; ++i) {
        if (!std::isdigit((unsigned char)v[i])) return false;
    }
    return true;
}

std::string tomlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c == '\n') {
            out += "\\n";
            continue;
        }
        if (c == '\r') continue;
        out.push_back(c);
    }
    return out;
}

std::string kimiActualModel(const std::string& alias) {
    size_t slash = alias.find('/');
    if (slash != std::string::npos) return alias.substr(slash + 1);
    return alias;
}

std::atomic<long long> g_patch_seq{0};

std::string dshRunPatchPath() {
    return g_data_dir + "/agents/deepseek/run-" + std::to_string((long long)getpid()) + "-" +
           std::to_string(nowMs()) + "-" + std::to_string(++g_patch_seq) + ".patch.yml";
}

// 运行前准备：把 API Key / Base URL / 工作模式 / 权限 / 推理强度转成环境变量、配置文件和额外参数。
// dsh_sdk_patch 非空时按 SDK JSON-RPC 运行方式写独立 --patch（工作模式默认预设 + 模型/规格），
// 返回补丁路径由调用方传给 dsh --profile sdk-preset 并在运行后清理。
bool prepareAgentRun(const std::string& agent, const AgentCfg& a, const std::string& model,
                     std::map<std::string, std::string>& env, std::vector<std::string>& extra,
                     std::string& err, std::string* dsh_sdk_patch = nullptr) {
    std::string keyVar, baseVar;
    agentKeyVars(agent, keyVar, baseVar);
    if (!keyVar.empty() && !a.api_key.empty()) env[keyVar] = a.api_key;
    if (!baseVar.empty() && !a.base_url.empty()) env[baseVar] = a.base_url;

    if (agent == "codebuddy") {
        if (!a.mode.empty()) {
            // 工作模式独立于权限：--tool-mode 选工作组合；PTC/极简需要能力开关。
            if (a.mode == "ptc" || a.mode == "minimal") env["CODEBUDDY_CODE_MODE_ENABLED"] = "1";
            extra.push_back("--tool-mode");
            extra.push_back(a.mode);
        }
        if (!a.permission_mode.empty() && a.permission_mode != "default") {
            if (a.permission_mode == "yolo") {
                extra.push_back("-y");
            } else {
                extra.push_back("--permission-mode");
                extra.push_back(a.permission_mode);
            }
        }
        if (!a.reasoning_effort.empty()) {
            extra.push_back("--effort");
            extra.push_back(a.reasoning_effort);
        }
        if (!a.context_window.empty()) {
            extra.push_back("--context-window");
            extra.push_back(a.context_window);
        }
    } else if (agent == "kimi") {
        if (a.permission_mode == "yolo") extra.push_back("-y");
        else if (a.permission_mode == "auto") extra.push_back("--auto");
        else if (a.permission_mode == "plan") extra.push_back("--plan");
        bool managed = !a.api_key.empty() || !a.base_url.empty() || !a.reasoning_effort.empty();
        if (managed) {
            if (model.empty()) {
                err = "kimi 使用插件管理的 API Key/Base URL/推理强度时，请先在模型配置里选择大模型";
                return false;
            }
            std::string effKey = agentEffectiveKey(agent, a);
            if (effKey.empty()) {
                err = "kimi 需要先填写 API Key";
                return false;
            }
            if (g_data_dir.empty()) {
                err = "插件数据目录未初始化";
                return false;
            }
            std::string home = g_data_dir + "/agents/kimi/home";
            if (!ensureDirs(home)) {
                err = "无法创建插件数据目录";
                return false;
            }
            std::string base = agentEffectiveBaseUrl(agent, a);
            if (base.empty()) base = "https://api.moonshot.cn/v1";
            std::string effort = a.reasoning_effort.empty() ? "high" : a.reasoning_effort;
            std::string actual = kimiActualModel(model);
            std::string cfg;
            cfg += "default_model = \"" + tomlEscape(model) + "\"\n\n";
            cfg += "[thinking]\nenabled = true\neffort = \"" + tomlEscape(effort) + "\"\n\n";
            cfg += "[providers.plugin]\ntype = \"openai\"\n";
            cfg += "api_key = \"" + tomlEscape(effKey) + "\"\n";
            cfg += "base_url = \"" + tomlEscape(base) + "\"\n\n";
            cfg += "[models.\"" + tomlEscape(model) + "\"]\n";
            cfg += "provider = \"plugin\"\n";
            cfg += "model = \"" + tomlEscape(actual) + "\"\n";
            cfg += "max_context_size = 1000000\n";
            cfg += "capabilities = [ \"thinking\", \"tool_use\" ]\n";
            cfg += "display_name = \"" + tomlEscape(model) + "\"\n";
            cfg += "support_efforts = [ \"low\", \"high\", \"max\" ]\n";
            cfg += "default_effort = \"" + tomlEscape(effort) + "\"\n";
            if (!writeFileAtomic(home + "/config.toml", cfg, err)) return false;
            env["KIMI_CODE_HOME"] = home;
        }
    } else if (agent == "deepseek") {
        if (!a.permission_mode.empty()) env["DSH_PERMISSION_MODE"] = a.permission_mode;
        const bool sdk_mode = dsh_sdk_patch != nullptr;
        bool needPatch = sdk_mode || !model.empty() || !a.reasoning_effort.empty();
        if (needPatch && g_data_dir.empty()) {
            err = "插件数据目录未初始化";
            return false;
        }
        if (!g_data_dir.empty()) {
            std::string home = g_data_dir + "/agents/deepseek/home";
            if (!ensureDirs(home)) {
                err = "无法创建插件数据目录";
                return false;
            }
            env["DSH_HOME"] = home;
            if (sdk_mode) {
                // 每次运行独立补丁：默认工作模式预设与模型/规格都在一份 --patch 里，
                // 并发任务互不覆盖；工作模式只影响 Agent 组合，权限仍由 DSH_PERMISSION_MODE。
                std::string m = model.empty() ? std::string("deepseek-flash") : model;
                std::string wm = a.mode.empty() ? std::string("standard") : a.mode;
                std::string patch = "- id: agent-preset-registry\n  config:\n    default: ";
                patch += json(wm).dump();
                patch += "\n- id: agent-default-model\n  config:\n    provider: deepseek-official\n    model: ";
                patch += json(m).dump();
                patch += "\n";
                if (!a.reasoning_effort.empty())
                    patch += std::string("    reasoningEffort: ") + json(a.reasoning_effort).dump() + "\n";
                std::string ppath = dshRunPatchPath();
                if (!writeFileAtomic(ppath, patch, err)) return false;
                *dsh_sdk_patch = ppath;
            } else if (needPatch) {
                std::string m = model.empty() ? std::string("deepseek-flash") : model;
                std::string patch = "- id: agent-default-model\n  config:\n    provider: deepseek-official\n    model: ";
                patch += json(m).dump();
                patch += "\n";
                if (!a.reasoning_effort.empty())
                    patch += std::string("    reasoningEffort: ") + json(a.reasoning_effort).dump() + "\n";
                std::string ppath = g_data_dir + "/agents/deepseek/profile.patch.yml";
                if (!writeFileAtomic(ppath, patch, err)) return false;
                extra.push_back("--patch");
                extra.push_back(ppath);
            }
        }
    }
    return true;
}

std::map<std::string, std::string> effectiveEnv(const std::map<std::string, std::string>& over) {
    std::map<std::string, std::string> m;
    if (environ) {
        for (char** e = environ; *e; ++e) {
            std::string s(*e);
            size_t p = s.find('=');
            if (p != std::string::npos) m[s.substr(0, p)] = s.substr(p + 1);
        }
    }
    for (const auto& kv : over) m[kv.first] = kv.second;
    return m;
}

bool resolveCommand(const std::string& cmd, const std::map<std::string, std::string>& env,
                    std::string& out) {
    std::string c = trimCopy(cmd);
    if (c.empty()) return false;
    if (c.find('/') != std::string::npos) {
        struct stat st;
        if (stat(c.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(c.c_str(), X_OK) == 0) {
            out = c;
            return true;
        }
        return false;
    }
    std::string path = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    auto it = env.find("PATH");
    if (it != env.end()) path = it->second;
    size_t pos = 0;
    while (pos <= path.size()) {
        size_t e = path.find(':', pos);
        std::string d = path.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        if (d.empty()) d = ".";
        std::string p = (d.back() == '/' ? d : d + "/") + c;
        struct stat st;
        if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(p.c_str(), X_OK) == 0) {
            out = p;
            return true;
        }
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    return false;
}

bool dirExists(const std::string& d) {
    struct stat st;
    return stat(d.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// 合并环境变量并为托管 Agent 注入安装目录 bin 与常见 node 路径。
std::map<std::string, std::string> agentEnv(const std::string& agent, const AgentCfg& a) {
    std::map<std::string, std::string> env = effectiveEnv(a.env);
    std::string prepend;
    std::string prefix = managedPrefix(agent);
    if (!prefix.empty()) {
        std::string bindir = prefix + "/node_modules/.bin";
        if (dirExists(bindir)) prepend += bindir + ":";
    }
    for (const char* d : {"/usr/local/lib/node_v24/bin", "/usr/local/bin"}) {
        if (dirExists(d)) prepend += std::string(d) + ":";
    }
    if (!prepend.empty()) {
        auto it = env.find("PATH");
        std::string cur = it == env.end() ? std::string("/usr/bin:/bin") : it->second;
        if (cur.compare(0, prepend.size(), prepend) != 0) env["PATH"] = prepend + cur;
    }
    return env;
}

bool resolveAgentCommand(const std::string& agent, const AgentCfg& a,
                         std::map<std::string, std::string>& env, std::string& out) {
    env = agentEnv(agent, a);
    std::string mp = managedBinPath(agent, a);
    if (!mp.empty()) {
        struct stat st;
        if (stat(mp.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(mp.c_str(), X_OK) == 0) {
            out = mp;
            return true;
        }
    }
    return resolveCommand(a.command, env, out);
}

// 异步任务运行控制：取消标记、累计输出字节与最近输出去 ANSI 片段。
struct RunCtrl {
    std::atomic<bool> cancel{false};
    std::atomic<bool> cancelled{false};
    std::atomic<long long> bytes{0};
    std::atomic<long long> last_output_ms{0};
    std::mutex mu;
    std::string tail;
    void feed(const char* data, size_t n) {
        if (!data || n == 0) return;
        bytes.fetch_add((long long)n);
        last_output_ms.store(nowMs());
        std::lock_guard<std::mutex> lk(mu);
        tail.append(data, n);
        if (tail.size() > 4096) tail.erase(0, tail.size() - 4096);
    }
    std::string tailText() {
        std::lock_guard<std::mutex> lk(mu);
        return tail;
    }
    void reset() {
        cancel.store(false);
        cancelled.store(false);
        bytes.store(0);
        last_output_ms.store(0);
        std::lock_guard<std::mutex> lk(mu);
        tail.clear();
    }
};

// fork + execve 运行进程组，并发读 stdout/stderr，超时/取消杀整个进程组。
bool runProcess(const std::string& exe, const std::vector<std::string>& args,
                const std::map<std::string, std::string>& env_over, const std::string& workdir,
                int timeout_ms, std::string& out, std::string& err_out, int& exit_code,
                bool& timed_out, bool& out_truncated, std::string& err, RunCtrl* ctrl = nullptr) {
    out.clear();
    err_out.clear();
    exit_code = -1;
    timed_out = false;
    out_truncated = false;
    err.clear();

    std::map<std::string, std::string> envmap = effectiveEnv(env_over);
    std::vector<std::string> envs;
    envs.reserve(envmap.size());
    for (const auto& kv : envmap) envs.push_back(kv.first + "=" + kv.second);
    std::vector<char*> envp;
    envp.reserve(envs.size() + 1);
    for (auto& s : envs) envp.push_back(const_cast<char*>(s.c_str()));
    envp.push_back(nullptr);

    std::vector<std::string> argv_s;
    argv_s.reserve(args.size() + 1);
    argv_s.push_back(exe);
    for (const auto& a : args) argv_s.push_back(a);
    std::vector<char*> argv;
    argv.reserve(argv_s.size() + 1);
    for (auto& s : argv_s) argv.push_back(const_cast<char*>(s.c_str()));
    argv.push_back(nullptr);

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(out_pipe) != 0) {
        err = "创建输出管道失败";
        return false;
    }
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        err = "创建错误管道失败";
        return false;
    }
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        err = "打开 /dev/null 失败";
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(devnull);
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        err = std::string("fork 失败: ") + strerror(e);
        return false;
    }
    if (pid == 0) {
        setpgid(0, 0);
        if (!workdir.empty() && chdir(workdir.c_str()) != 0) _exit(126);
        if (dup2(devnull, STDIN_FILENO) < 0 || dup2(out_pipe[1], STDOUT_FILENO) < 0 ||
            dup2(err_pipe[1], STDERR_FILENO) < 0)
            _exit(126);
        close(devnull);
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        execve(exe.c_str(), argv.data(), envp.data());
        _exit(127);
    }

    close(devnull);
    close(out_pipe[1]);
    close(err_pipe[1]);
    fcntl(out_pipe[0], F_SETFL, fcntl(out_pipe[0], F_GETFL) | O_NONBLOCK);
    fcntl(err_pipe[0], F_SETFL, fcntl(err_pipe[0], F_GETFL) | O_NONBLOCK);

    if (timeout_ms <= 0) timeout_ms = 1000;
    long long deadline = nowMs() + (long long)timeout_ms;
    bool out_open = true, err_open = true, exited = false;
    int status = 0;
    char buf[8192];
    if (ctrl) {
        ctrl->bytes.store(0);
        ctrl->last_output_ms.store(nowMs());
    }

    while (true) {
        if (!exited) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || w < 0) exited = true;
        }
        if (exited && !out_open && !err_open) break;
        if (ctrl && ctrl->cancel.load()) {
            ctrl->cancelled.store(true);
            if (!exited) {
                kill(-pid, SIGKILL);
                kill(pid, SIGKILL);
            }
            break;
        }
        if (nowMs() >= deadline) {
            if (!exited) {
                timed_out = true;
                kill(-pid, SIGKILL);
                kill(pid, SIGKILL);
            }
            break;
        }
        struct pollfd fds[2];
        int nf = 0;
        int oi = -1, ei = -1;
        if (out_open) {
            fds[nf].fd = out_pipe[0];
            fds[nf].events = POLLIN | POLLHUP | POLLERR;
            fds[nf].revents = 0;
            oi = nf++;
        }
        if (err_open) {
            fds[nf].fd = err_pipe[0];
            fds[nf].events = POLLIN | POLLHUP | POLLERR;
            fds[nf].revents = 0;
            ei = nf++;
        }
        long long remain = deadline - nowMs();
        int wait_ms = (int)std::min<long long>(remain > 0 ? remain : 1, exited ? 20 : 100);
        int pr = poll(fds, nf, wait_ms);
        if (pr <= 0) continue;
        if (oi >= 0 && (fds[oi].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(out_pipe[0], buf, sizeof buf);
            if (n > 0) {
                if (ctrl) ctrl->feed(buf, (size_t)n);
                if (out.size() < kMaxCaptureBytes) {
                    size_t room = kMaxCaptureBytes - out.size();
                    if ((size_t)n > room) {
                        out.append(buf, room);
                        out_truncated = true;
                    } else {
                        out.append(buf, (size_t)n);
                    }
                } else {
                    out_truncated = true;
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                close(out_pipe[0]);
                out_open = false;
            }
        }
        if (ei >= 0 && (fds[ei].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(err_pipe[0], buf, sizeof buf);
            if (n > 0) {
                if (ctrl) ctrl->feed(buf, (size_t)n);
                if (err_out.size() < kMaxCaptureBytes) {
                    size_t room = kMaxCaptureBytes - err_out.size();
                    err_out.append(buf, std::min((size_t)n, room));
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                close(err_pipe[0]);
                err_open = false;
            }
        }
    }

    if (out_open) close(out_pipe[0]);
    if (err_open) close(err_pipe[0]);
    if (!exited) {
        int st2 = 0;
        while (waitpid(pid, &st2, 0) < 0 && errno == EINTR) {
        }
        status = st2;
        exited = true;
    }
    if (ctrl && ctrl->cancelled.load()) {
        err = "任务已取消";
        return false;
    }
    if (timed_out) {
        err = "执行超时（" + std::to_string(timeout_ms) + " ms）";
        return false;
    }
    if (WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
        if (exit_code == 0) return true;
        err = "CLI 返回非零退出码 " + std::to_string(exit_code);
    } else if (WIFSIGNALED(status)) {
        exit_code = 128 + WTERMSIG(status);
        err = "CLI 被信号终止（signal " + std::to_string(WTERMSIG(status)) + "）";
    } else {
        err = "CLI 退出状态未知";
    }
    std::string tail = clampUtf8(trimCopy(err_out), 500);
    if (!tail.empty()) {
        err += "：" + tail;
    } else {
        std::string otail = clampUtf8(trimCopy(out), 300);
        if (!otail.empty()) err += "：" + otail;
    }
    return false;
}

std::string contentFromOpenAi(const json& doc) {
    if (!doc.is_object() || !doc.contains("choices") || !doc["choices"].is_array() ||
        doc["choices"].empty())
        return std::string();
    const json& ch = doc["choices"][0];
    if (!ch.is_object() || !ch.contains("message") || !ch["message"].is_object()) return std::string();
    const json& m = ch["message"];
    if (m.contains("content") && m["content"].is_string()) return m["content"].get<std::string>();
    return std::string();
}

// CLI 包装输出（如 {type,result} / {content}）与模型直接输出的业务 JSON 要区分开：
// 后者可能自带 content 字段（如 IDE 提示词提炼的 {summary,content}），不能把外层剥掉。
bool looksLikeCliWrapper(const json& doc) {
    if (!doc.is_object()) return false;
    if (doc.size() <= 1) return true;
    for (const char* k : {"type", "role", "id", "model", "object", "usage", "session_id", "subtype"}) {
        if (doc.contains(k)) return true;
    }
    return false;
}

// 解析 CLI 输出：纯文本、单个 JSON、NDJSON（stream-json）与 OpenAI choices 形状。
std::string extractCliText(const std::string& raw) {
    std::string s = trimCopy(stripAnsi(raw));
    if (s.empty()) return std::string();
    json doc = json::parse(s, nullptr, false);
    if (!doc.is_discarded()) {
        if (doc.is_object()) {
            std::string c = contentFromOpenAi(doc);
            if (!c.empty()) return c;
            if (looksLikeCliWrapper(doc)) {
                if (doc.contains("result") && doc["result"].is_string())
                    return doc["result"].get<std::string>();
                if (doc.contains("content") && doc["content"].is_string())
                    return doc["content"].get<std::string>();
                if (doc.contains("text") && doc["text"].is_string())
                    return doc["text"].get<std::string>();
                if (doc.contains("message") && doc["message"].is_string())
                    return doc["message"].get<std::string>();
            }
        } else if (doc.is_string()) {
            return doc.get<std::string>();
        }
    }
    if (s.find('\n') != std::string::npos) {
        std::string result, acc;
        bool parsed_any = false;
        size_t pos = 0;
        while (pos <= s.size()) {
            size_t nl = s.find('\n', pos);
            std::string line = s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            if (nl == std::string::npos)
                pos = s.size() + 1;
            else
                pos = nl + 1;
            line = trimCopy(line);
            if (line.empty() || line[0] != '{') continue;
            json j = json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) continue;
            parsed_any = true;
            std::string type = j.value("type", std::string());
            if (j.contains("result") && j["result"].is_string())
                result = j["result"].get<std::string>();
            if (type == "assistant" && j.contains("message") && j["message"].is_object()) {
                const json& m = j["message"];
                if (m.contains("content") && m["content"].is_array()) {
                    for (const auto& part : m["content"]) {
                        if (part.is_object() && part.value("type", std::string()) == "text" &&
                            part.contains("text") && part["text"].is_string())
                            acc += part["text"].get<std::string>();
                    }
                }
                if (m.contains("content") && m["content"].is_string())
                    acc += m["content"].get<std::string>();
            }
            if (j.contains("delta") && j["delta"].is_string())
                acc += j["delta"].get<std::string>();
            if (type == "result" && result.empty() && j.contains("content") &&
                j["content"].is_string())
                result = j["content"].get<std::string>();
        }
        if (!result.empty()) return result;
        if (!acc.empty()) return acc;
        if (parsed_any) return s;
    }
    return s;
}

std::vector<std::string> buildArgs(const AgentCfg& a, const std::string& prompt,
                                   const std::string& model,
                                   const std::vector<std::string>& extra) {
    std::vector<std::string> out;
    bool flags_done = false;
    auto appendModelArgs = [&]() {
        if (!flags_done) {
            flags_done = true;
            if (!model.empty()) {
                for (const auto& raw : a.model_args) {
                    std::string s = raw;
                    replaceAll(s, "{model}", model);
                    replaceAll(s, "{prompt}", prompt);
                    out.push_back(s);
                }
            }
            for (const auto& e : extra) out.push_back(e);
        }
    };
    bool has_prompt = false;
    for (const auto& raw : a.args) {
        std::string s = raw;
        if (s == "{extra}") {
            appendModelArgs();
            continue;
        }
        if (s.find("{prompt}") != std::string::npos) {
            appendModelArgs();
            has_prompt = true;
            replaceAll(s, "{prompt}", prompt);
        }
        replaceAll(s, "{model}", model);
        out.push_back(s);
    }
    if (!has_prompt) {
        appendModelArgs();
        out.push_back(prompt);
    }
    return out;
}

json doAbout() {
    std::string path = configPath();
    std::string t;
    t += "在设备上执行编程 CLI，把输出解析为文本回复。\n";
    t += "界面按 Agent 分页（codebuddy / kimi / deepseek / custom）：「总览」查看设备当前 Node/npm 版本、"
         "各 Agent 当前版本、已安装版本与可升级版本；codebuddy / kimi / deepseek 页为会话式工作台"
         "（最近 100 个历史会话、切换续聊、底部模型/规格/权限选择与配置抽屉），各页也可安装与更新。\n";
    t += "「最新版本检查」通过 npm view 读取配置的 npm_package 最新版本；可升级为 true 表示最新版本高于当前版本。\n";
    t += "安装/更新把编程 CLI 安装到插件托管目录（npm --prefix，无需 root），也可用 install_command 自定义。\n";
    t += "模型配置：API Key / Base URL 保存在 config.json（0600，不回显）；运行时按 Agent 写入环境变量或隔离配置。\n";
    t += "大模型：codebuddy/kimi 通过 model_args（--model {model}）传递；deepseek 写入 --patch 的 agent-default-model。\n";
    t += "模型规格与权限：codebuddy 用 --effort/--context-window/--permission-mode，kimi 用 thinking.effort 与 -y/--auto/--plan，dsh 用 reasoningEffort 与 DSH_PERMISSION_MODE。\n";
    t += "参数占位：{prompt} 是提示词；{extra} 是模型/权限等附加参数插入位置（一般无需手写）；模型非空时才追加 model_args（{model} 占位）。\n";
    t += "会话历史：sessions / session_get 支持 agent=codebuddy|kimi|deepseek 读取最近 100 个历史会话与消息；"
         "run 传 session_id 继续该会话（自动沿用历史会话的工作目录），新会话默认落在插件 data 目录的 workspace。\n";
    t += "管理台 AI 助手：模型设置选择「Agent 插件」，填设备、插件 coding-agent、操作 run，"
         "保存后 AI 对话、表单辅助与插件 IDE 都会经这个插件调用。\n";
    t += "异步长任务：IDE 等长耗时开发任务使用 job_start 提交（默认超时 30 分钟，上限 60 分钟），"
         "job_get 查看状态/耗时/输出字节/最近输出，job_list 列出任务，job_cancel 取消并终止进程组；"
         "同一设备最多 4 个并发任务，request_id 支持幂等重试；run 保留同步短任务（上限 115 秒）。\n";
    t += "配置文件：" + (path.empty() ? std::string("（插件数据目录未初始化）") : path) + "\n";
    return okJson(json{{"text", t}});
}

std::string argsPreview(const std::vector<std::string>& args) {
    std::string s;
    for (const auto& a : args) {
        if (a == "{extra}") continue;
        if (!s.empty()) s += " ";
        s += a;
    }
    return clampUtf8(s, 160);
}

std::string pickVersionText(const std::string& raw) {
    std::string s = trimCopy(raw);
    if (s.empty()) return s;
    size_t i = 0;
    while (i < s.size() && !(s[i] >= '0' && s[i] <= '9')) ++i;
    if (i >= s.size()) return s;
    size_t j = i;
    while (j < s.size()) {
        char c = s[j];
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '.' || c == '-' || c == '+')
            ++j;
        else
            break;
    }
    return s.substr(i, j - i);
}

int compareVersions(const std::string& a, const std::string& b) {
    std::string x = pickVersionText(a), y = pickVersionText(b);
    auto split = [](const std::string& s, std::vector<long long>& nums, std::string& pre) {
        std::string core = s;
        size_t plus = core.find('+');
        if (plus != std::string::npos) core = core.substr(0, plus);
        size_t dash = core.find('-');
        if (dash != std::string::npos) {
            pre = core.substr(dash + 1);
            core = core.substr(0, dash);
        }
        size_t pos = 0;
        while (pos <= core.size()) {
            size_t e = core.find('.', pos);
            std::string tok = core.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            long long v = 0;
            for (char c : tok) {
                if (c >= '0' && c <= '9') v = v * 10 + (c - '0');
                else break;
            }
            nums.push_back(v);
            if (e == std::string::npos) break;
            pos = e + 1;
        }
    };
    std::vector<long long> xn, yn;
    std::string xp, yp;
    split(x, xn, xp);
    split(y, yn, yp);
    size_t n = std::max(xn.size(), yn.size());
    for (size_t i = 0; i < n; ++i) {
        long long xv = i < xn.size() ? xn[i] : 0;
        long long yv = i < yn.size() ? yn[i] : 0;
        if (xv != yv) return xv < yv ? -1 : 1;
    }
    if (xp.empty() && !yp.empty()) return 1;
    if (!xp.empty() && yp.empty()) return -1;
    if (xp != yp) return xp < yp ? -1 : 1;
    return 0;
}

std::string findToolPath(const std::string& name, const std::map<std::string, std::string>& env) {
    std::string p;
    if (resolveCommand(name, env, p)) return p;
    const char* cands[] = {
        "/usr/local/lib/node_v24/bin/node", "/usr/local/bin/node", "/usr/bin/node",
        "/usr/local/lib/node_v24/bin/npm", "/usr/local/bin/npm", "/usr/bin/npm",
    };
    for (const char* c : cands) {
        std::string s(c);
        size_t slash = s.find_last_of('/');
        if (slash == std::string::npos || s.substr(slash + 1) != name) continue;
        struct stat st;
        if (stat(c, &st) == 0 && S_ISREG(st.st_mode) && access(c, X_OK) == 0) return s;
    }
    return std::string();
}

struct RuntimeInfo {
    std::string node_path;
    std::string node_version;
    std::string npm_path;
    std::string npm_version;
};

RuntimeInfo collectRuntime() {
    RuntimeInfo rt;
    AgentCfg def;
    std::map<std::string, std::string> env = agentEnv("", def);
    rt.node_path = findToolPath("node", env);
    if (!rt.node_path.empty()) {
        std::string out, errout, rerr;
        int code = -1;
        bool tout = false, trunc = false;
        bool ok = runProcess(rt.node_path, {"--version"}, env, "", 3000, out, errout, code,
                             tout, trunc, rerr);
        if (ok || !out.empty()) rt.node_version = pickVersionText(firstLine(out.empty() ? errout : out, 120));
    }
    rt.npm_path = findToolPath("npm", env);
    if (!rt.npm_path.empty()) {
        std::string out, errout, rerr;
        int code = -1;
        bool tout = false, trunc = false;
        bool ok = runProcess(rt.npm_path, {"--version"}, env, "", 5000, out, errout, code,
                             tout, trunc, rerr);
        if (ok || !out.empty()) rt.npm_version = pickVersionText(firstLine(out.empty() ? errout : out, 120));
    }
    return rt;
}

struct LatestCache {
    long long ts = 0;
    std::string version;
    std::string error;
};
std::mutex g_latest_mu;
std::map<std::string, LatestCache> g_latest_cache;
const long long kLatestTtlMs = 5 * 60 * 1000;

std::string parseNpmVersionOutput(const std::string& raw) {
    std::string s = trimCopy(raw);
    if (s.empty()) return s;
    json doc = json::parse(s, nullptr, false);
    if (!doc.is_discarded()) {
        if (doc.is_string()) return trimCopy(doc.get<std::string>());
        if (doc.is_array() && !doc.empty()) {
            const json& last = doc.back();
            if (last.is_string()) return trimCopy(last.get<std::string>());
        }
    }
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    size_t nl = s.find('\n');
    if (nl != std::string::npos) s = s.substr(0, nl);
    return pickVersionText(trimCopy(s));
}

void queryNpmLatest(const std::string& pkg, std::string& version, std::string& error) {
    version.clear();
    error.clear();
    long long now = nowMs();
    {
        std::lock_guard<std::mutex> lk(g_latest_mu);
        auto it = g_latest_cache.find(pkg);
        if (it != g_latest_cache.end() && it->second.ts > 0 && now - it->second.ts < kLatestTtlMs) {
            version = it->second.version;
            error = it->second.error;
            return;
        }
    }
    AgentCfg def;
    std::map<std::string, std::string> env = agentEnv("", def);
    std::string npm = findToolPath("npm", env);
    if (npm.empty()) {
        error = "未找到 npm，无法检查最新版本";
    } else {
        std::string out, errout, rerr;
        int code = -1;
        bool tout = false, trunc = false;
        bool ok = runProcess(npm, {"view", pkg, "version", "--json"}, env, "", 8000, out,
                             errout, code, tout, trunc, rerr);
        if (!ok) {
            std::string detail = firstLine(errout.empty() ? out : errout, 160);
            if (!rerr.empty()) error = rerr;
            else if (!detail.empty()) error = detail;
            else error = "npm view 失败";
        } else {
            version = parseNpmVersionOutput(out);
            if (version.empty()) error = "npm 未返回版本号";
        }
    }
    std::lock_guard<std::mutex> lk(g_latest_mu);
    LatestCache entry;
    entry.ts = now;
    entry.version = version;
    entry.error = error;
    g_latest_cache[pkg] = entry;
}

bool parseOptBool(const json& p, const char* key, bool def_val) {
    if (!p.is_object() || !p.contains(key)) return def_val;
    const json& v = p[key];
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number_integer()) return v.get<long long>() != 0;
    return def_val;
}

std::string optAgentParam(const json& p) {
    if (!p.is_object() || !p.contains("agent") || !p["agent"].is_string()) return std::string();
    return canonAgentName(p["agent"].get<std::string>());
}

json buildProbeItems(const Config& cfg, const std::string& only_agent, bool check_updates) {
    json items = json::array();
    for (const auto& kv : cfg.agents) {
        if (!only_agent.empty() && kv.first != only_agent) continue;
        const AgentCfg& a = kv.second;
        std::map<std::string, std::string> env;
        std::string resolved;
        bool ok = resolveAgentCommand(kv.first, a, env, resolved);
        json it;
        it["agent"] = kv.first;
        it["command"] = a.command;
        it["model"] = a.model;
        it["models"] = modelOptionList(kv.first);
        it["modes"] = modeOptions(kv.first);
        it["permissions"] = permissionOptions(kv.first);
        it["timeout_ms"] = a.timeout_ms;
        it["default"] = (kv.first == cfg.default_agent);
        it["available"] = ok;
        it["resolved"] = ok ? resolved : "";
        it["version"] = "";
        it["managed"] = a.managed;
        it["install_package"] = a.npm_package;
        it["installed_version"] = a.installed_version;
        it["installed_path"] = a.installed_path;
        if (ok) {
            std::vector<std::string> vargs = {"--version"};
            std::string out, errout, rerr;
            int code = -1;
            bool tout = false, trunc = false;
            bool rok = runProcess(resolved, vargs, env, "", 3000, out, errout, code, tout,
                                  trunc, rerr);
            if (rok) {
                it["version"] = firstLine(out.empty() ? errout : out, 120);
            } else if (!out.empty()) {
                it["version"] = firstLine(out, 120);
            }
        }
        std::string current = pickVersionText(
            !a.installed_version.empty() ? a.installed_version : it["version"].get<std::string>());
        it["current_version"] = current;
        it["latest_version"] = "";
        it["upgradable"] = false;
        it["latest_error"] = "";
        it["upgrade_note"] = "";
        if (check_updates) {
            std::string pkg = trimCopy(a.npm_package);
            std::string icmd = trimCopy(a.install_command);
            std::string latest, lerr;
            if (!icmd.empty()) {
                lerr = "自定义安装命令，最新版本以安装源为准";
            } else if (pkg.empty()) {
                lerr = "未配置 npm_package";
            } else {
                queryNpmLatest(pkg, latest, lerr);
            }
            it["latest_version"] = latest;
            it["latest_error"] = lerr;
            if (!latest.empty() && !current.empty()) {
                bool up = compareVersions(latest, current) > 0;
                it["upgradable"] = up;
                it["upgrade_note"] = up ? ("可升级到 " + latest) : "已是最新";
            } else if (!latest.empty()) {
                it["upgrade_note"] = "当前版本未知，可安装最新版本";
            } else {
                it["upgrade_note"] = lerr;
            }
        }
        items.push_back(it);
    }
    return items;
}

json doProbe(const json& p) {
    Config cfg;
    std::string lerr;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!loadConfigLocked(cfg, lerr)) return failJson(lerr);
    }
    std::string only = optAgentParam(p);
    bool check_updates = parseOptBool(p, "check_updates", false);
    json items = buildProbeItems(cfg, only, check_updates);
    int avail = 0;
    for (const auto& it : items) {
        if (it.value("available", false)) ++avail;
    }
    json data;
    data["items"] = items;
    data["default_agent"] = cfg.default_agent;
    data["config_path"] = configPath();
    data["checked_updates"] = check_updates;
    data["text"] = "默认 Agent：" + cfg.default_agent + "；可用 " + std::to_string(avail) + " / " +
                   std::to_string((int)items.size()) + " 个";
    return okJson(data);
}

json doRuntime() {
    RuntimeInfo rt = collectRuntime();
    std::string default_agent = "codebuddy";
    std::string lerr;
    Config cfg;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (loadConfigLocked(cfg, lerr)) default_agent = cfg.default_agent;
    }
    json data;
    data["node_version"] = rt.node_version;
    data["node_path"] = rt.node_path;
    data["npm_version"] = rt.npm_version;
    data["npm_path"] = rt.npm_path;
    data["default_agent"] = default_agent;
    data["config_path"] = configPath();
    std::string text = "Node " + (rt.node_version.empty() ? std::string("未检测到") : rt.node_version) +
                       "；npm " +
                       (rt.npm_version.empty() ? std::string("未检测到") : rt.npm_version);
    data["text"] = text;
    return okJson(data);
}

json doAgentStatus(const json& p) {
    Config cfg;
    std::string lerr;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!loadConfigLocked(cfg, lerr)) return failJson(lerr);
    }
    std::string agent = optAgentParam(p);
    if (agent.empty()) agent = cfg.default_agent;
    bool check_updates = parseOptBool(p, "check_updates", false);
    json items = buildProbeItems(cfg, agent, check_updates);
    if (!items.is_array() || items.empty())
        return failJson("未知的 agent: " + clampUtf8(agent, 60));
    json item = items[0];
    RuntimeInfo rt = collectRuntime();
    item["node_version"] = rt.node_version;
    item["node_path"] = rt.node_path;
    item["npm_version"] = rt.npm_version;
    item["npm_path"] = rt.npm_path;
    item["default_agent"] = cfg.default_agent;
    item["config_path"] = configPath();
    std::string text = agent + " 当前版本 " +
                       (item.value("current_version", std::string()).empty()
                            ? std::string("未知")
                            : item.value("current_version", std::string()));
    if (!item.value("latest_version", std::string()).empty())
        text += "；可升级版本 " + item.value("latest_version", std::string());
    item["text"] = text;
    return okJson(item);
}

json doConfigGet(const json& p) {
    Config cfg;
    std::string lerr;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!loadConfigLocked(cfg, lerr)) return failJson(lerr);
    }
    std::string only = optAgentParam(p);
    json items = json::array();
    json current;
    bool has_current = false;
    for (const auto& kv : cfg.agents) {
        if (!only.empty() && kv.first != only) continue;
        const AgentCfg& a = kv.second;
        std::vector<std::string> keys;
        for (const auto& e : a.env) keys.push_back(e.first);
        std::string env_keys;
        for (const auto& k : keys) {
            if (!env_keys.empty()) env_keys += ",";
            env_keys += k;
        }
        std::string effKey = agentEffectiveKey(kv.first, a);
        std::string effBase = agentEffectiveBaseUrl(kv.first, a);
        json it;
        it["agent"] = kv.first;
        it["command"] = a.command;
        it["model"] = a.model;
        it["timeout_ms"] = a.timeout_ms;
        it["workdir"] = a.workdir;
        it["env_keys"] = env_keys;
        it["args_preview"] = argsPreview(a.args);
        it["default"] = (kv.first == cfg.default_agent);
        it["npm_package"] = a.npm_package;
        it["npm_bin"] = a.npm_bin;
        it["install_command"] = a.install_command;
        it["api_key_set"] = !effKey.empty();
        it["api_key_status"] = effKey.empty() ? "未配置" : "已配置";
        it["base_url"] = effBase;
        it["reasoning_effort"] = a.reasoning_effort;
        it["context_window"] = a.context_window;
        it["mode"] = a.mode;
        it["permission_mode"] = a.permission_mode;
        it["managed"] = a.managed;
        it["installed_version"] = a.installed_version;
        it["installed_path"] = a.installed_path;
        it["installed_at"] = a.installed_at;
        items.push_back(it);
        if (!only.empty() && kv.first == only) {
            has_current = true;
            current["agent"] = kv.first;
            current["model"] = a.model.empty() ? "__default__" : a.model;
            current["base_url"] = effBase;
            current["reasoning_effort"] =
                a.reasoning_effort.empty() ? "__default__" : a.reasoning_effort;
            current["context_window"] =
                a.context_window.empty() ? "__default__" : a.context_window;
            current["mode"] = a.mode.empty() ? "__default__" : a.mode;
            current["permission_mode"] =
                a.permission_mode.empty() ? "__default__" : a.permission_mode;
            current["api_key_set"] = !effKey.empty();
            current["api_key_status"] = effKey.empty() ? "未配置" : "已配置";
        }
    }
    json data;
    data["items"] = items;
    if (has_current) data["current"] = current;
    data["default_agent"] = cfg.default_agent;
    data["max_output_bytes"] = (int)cfg.max_output_bytes;
    data["config_path"] = configPath();
    data["text"] = "默认 Agent：" + cfg.default_agent + "；配置：" +
                   (configPath().empty() ? std::string("（未初始化）") : configPath());
    return okJson(data);
}

json doConfigSet(const json& p) {
    std::string agent;
    bool has = false;
    std::string e;
    if (!optStr(p, "agent", agent, has, e)) return failJson(e);
    agent = trimCopy(agent);
    if (!agentNameOk(agent))
        return failJson("agent 名称不合法（1-32 位字母/数字/_/-，例如 codebuddy）");
    std::lock_guard<std::mutex> lk(g_mu);
    Config cfg;
    std::string lerr;
    if (!loadConfigLocked(cfg, lerr)) return failJson(lerr);
    if (cfg.agents.find(agent) == cfg.agents.end()) {
        std::string canon = canonAgentName(agent);
        if (cfg.agents.count(canon)) agent = canon;
    }
    auto it = cfg.agents.find(agent);
    AgentCfg a;
    if (it != cfg.agents.end()) {
        a = it->second;
    } else {
        a.args = {"-p", "{prompt}"};
        a.model_args = {"--model", "{model}"};
    }

    std::string s;
    bool h = false;
    bool any = false;
    if (!optStr(p, "command", s, h, e)) return failJson(e);
    if (h) {
        s = trimCopy(s);
        if (s.size() > 300 || !controlFree(s)) return failJson("command 过长或包含控制字符");
        a.command = s;
        any = true;
    }
    if (p.contains("args")) {
        if (!parseArgsValue(p["args"], a.args, e)) return failJson(e);
        any = true;
    }
    if (p.contains("model_args")) {
        if (!parseArgsValue(p["model_args"], a.model_args, e)) return failJson(e);
        any = true;
    }
    if (!optStr(p, "model", s, h, e)) return failJson(e);
    if (h) {
        s = trimCopy(s);
        if (s == "__default__") s.clear();
        if (s.size() > 128 || !controlFree(s)) return failJson("model 过长或包含控制字符");
        a.model = s;
        any = true;
    }
    if (p.contains("env")) {
        std::map<std::string, std::string> env;
        if (!parseEnvValue(p["env"], env, e)) return failJson(e);
        a.env = env;
        any = true;
    }
    std::string keyVar, baseVar;
    agentKeyVars(agent, keyVar, baseVar);
    bool clear_key = false;
    auto ck = p.find("clear_api_key");
    if (ck != p.end() && ck->is_boolean() && ck->get<bool>()) clear_key = true;
    if (clear_key) {
        a.api_key.clear();
        if (!keyVar.empty()) a.env.erase(keyVar);
        any = true;
    } else if (p.contains("api_key")) {
        if (!optStr(p, "api_key", s, h, e)) return failJson(e);
        if (h) {
            s = trimCopy(s);
            if (s.size() > 512 || !controlFree(s)) return failJson("api_key 过长或包含控制字符");
            if (!s.empty()) {
                a.api_key = s;
                if (!keyVar.empty()) a.env.erase(keyVar);
                any = true;
            }
        }
    }
    if (p.contains("base_url")) {
        if (!optStr(p, "base_url", s, h, e)) return failJson(e);
        if (h) {
            s = trimCopy(s);
            if (s.empty()) {
                a.base_url.clear();
                if (!baseVar.empty()) a.env.erase(baseVar);
                any = true;
            } else {
                if (!validBaseUrlValue(s))
                    return failJson("base_url 必须是 http:// 或 https:// 开头的地址");
                a.base_url = s;
                if (!baseVar.empty()) a.env.erase(baseVar);
                any = true;
            }
        }
    }
    if (p.contains("reasoning_effort")) {
        if (!optStr(p, "reasoning_effort", s, h, e)) return failJson(e);
        if (h) {
            s = trimCopy(s);
            if (s == "__default__") s.clear();
            if (!s.empty() && !validEffortValue(agent, s))
                return failJson("reasoning_effort 不支持该值: " + clampUtf8(s, 40));
            a.reasoning_effort = s;
            any = true;
        }
    }
    if (p.contains("context_window")) {
        if (!optStr(p, "context_window", s, h, e)) return failJson(e);
        if (h) {
            s = trimCopy(s);
            if (s == "__default__") s.clear();
            if (!s.empty() && !validContextWindowValue(s))
                return failJson("context_window 仅支持 auto/default/max 或 token 数（如 400000、1m）");
            a.context_window = s;
            any = true;
        }
    }
    if (p.contains("mode")) {
        if (!optStr(p, "mode", s, h, e)) return failJson(e);
        if (h) {
            s = trimCopy(s);
            if (s == "__default__" || s == "default") s.clear();
            if (!s.empty() && !validModeValue(agent, s))
                return failJson("mode 不支持该值: " + clampUtf8(s, 40));
            a.mode = s;
            any = true;
        }
    }
    if (p.contains("permission_mode")) {
        if (!optStr(p, "permission_mode", s, h, e)) return failJson(e);
        if (h) {
            s = trimCopy(s);
            if (s == "__default__" || s == "default") s.clear();
            if (!s.empty() && !validPermissionValue(agent, s))
                return failJson("permission_mode 不支持该值: " + clampUtf8(s, 40));
            a.permission_mode = s;
            any = true;
        }
    }
    if (!optStr(p, "workdir", s, h, e)) return failJson(e);
    if (h) {
        s = trimCopy(s);
        if (s.size() > 300 || !controlFree(s)) return failJson("workdir 过长或包含控制字符");
        if (!s.empty()) {
            struct stat st;
            if (stat(s.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
                return failJson("工作目录不存在或不是目录: " + clampUtf8(s, 200));
        }
        a.workdir = s;
        any = true;
    }
    long long tms = 0;
    bool ht = false;
    if (!optInt(p, "timeout_ms", tms, ht, e)) return failJson(e);
    if (ht) {
        if (tms < 500) tms = 500;
        if (tms > kMaxTimeoutMs) tms = kMaxTimeoutMs;
        a.timeout_ms = (int)tms;
        any = true;
    }
    long long max_out = 0;
    bool hmax = false;
    if (!optInt(p, "max_output_bytes", max_out, hmax, e)) return failJson(e);
    if (hmax) {
        if (max_out < 512) max_out = 512;
        if (max_out > (long long)kMaxOutputBytes) max_out = (long long)kMaxOutputBytes;
        cfg.max_output_bytes = (size_t)max_out;
        any = true;
    }
    if (!optStr(p, "npm_package", s, h, e)) return failJson(e);
    if (h) {
        s = trimCopy(s);
        if (s.size() > 200 || !controlFree(s)) return failJson("npm_package 过长或包含控制字符");
        a.npm_package = s;
        any = true;
    }
    if (!optStr(p, "npm_bin", s, h, e)) return failJson(e);
    if (h) {
        s = trimCopy(s);
        if (s.size() > 100 || !controlFree(s) || s.find('/') != std::string::npos)
            return failJson("npm_bin 过长、含控制字符或路径分隔符");
        a.npm_bin = s;
        any = true;
    }
    if (!optStr(p, "install_command", s, h, e)) return failJson(e);
    if (h) {
        s = trimCopy(s);
        if (s.size() > 1000 || !controlFree(s))
            return failJson("install_command 过长或包含控制字符");
        a.install_command = s;
        any = true;
    }
    if (!any) return failJson("没有可保存的字段");

    cfg.agents[agent] = a;
    bool set_default = false;
    auto sd = p.find("set_default");
    if (sd != p.end() && sd->is_boolean() && sd->get<bool>()) set_default = true;
    if (set_default) cfg.default_agent = agent;
    if (!saveConfigLocked(cfg, e)) return failJson(e);

    json data;
    data["text"] = "已保存 " + agent + " 配置";
    data["agent"] = agent;
    data["command"] = a.command;
    data["model"] = a.model;
    data["mode"] = a.mode;
    data["permission_mode"] = a.permission_mode;
    data["api_key_set"] = !agentEffectiveKey(agent, a).empty();
    data["timeout_ms"] = a.timeout_ms;
    data["default_agent"] = cfg.default_agent;
    data["config_path"] = configPath();
    return okJson(data);
}

std::string tailText(const std::string& out, const std::string& errout, size_t maxb) {
    std::string t = stripAnsi(trimCopy(out + (out.empty() || errout.empty() ? "" : "\n") + errout));
    return clampUtf8(t, maxb);
}

json doInstall(const json& p, bool is_update) {
    std::string agent;
    bool has = false;
    std::string e;
    if (!optStr(p, "agent", agent, has, e)) return failJson(e);
    agent = trimCopy(agent);
    if (!agentNameOk(agent)) return failJson("agent 名称不合法（1-32 位字母/数字/_/-）");
    agent = canonAgentName(agent);
    std::string version;
    bool hv = false;
    if (!optStr(p, "version", version, hv, e)) return failJson(e);
    version = trimCopy(version);
    if (version.size() > 64) return failJson("version 过长");
    if (!version.empty()) {
        for (unsigned char c : version) {
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  c == '.' || c == '-' || c == '_' || c == '+'))
                return failJson("version 只能包含字母、数字、. - _ +");
        }
    }

    Config cfg;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!loadConfigLocked(cfg, e)) return failJson(e);
    }
    auto ait = cfg.agents.find(agent);
    if (ait == cfg.agents.end()) {
        std::string names;
        for (const auto& kv : cfg.agents) {
            if (!names.empty()) names += ", ";
            names += kv.first;
        }
        return failJson("未知的 agent: " + clampUtf8(agent, 60) + "（可用：" + names + "）");
    }
    AgentCfg a = ait->second;
    std::string prefix = managedPrefix(agent);
    if (prefix.empty()) return failJson("插件数据目录未初始化，无法安装");
    if (!ensureDirs(prefix)) return failJson("无法创建托管安装目录: " + clampUtf8(prefix, 200));

    std::string pkg = trimCopy(a.npm_package);
    std::string ver = version.empty() ? std::string("latest") : version;
    std::string install_cmd = trimCopy(a.install_command);
    std::string rendered;
    if (!install_cmd.empty()) {
        rendered = install_cmd;
        replaceAll(rendered, "{prefix}", prefix);
        replaceAll(rendered, "{version}", version);
        replaceAll(rendered, "{package}", pkg);
    } else {
        if (pkg.empty())
            return failJson("agent " + agent + " 没有配置 npm_package 或 install_command，无法安装");
    }

    std::map<std::string, std::string> env = agentEnv(agent, a);
    std::string exe, args;
    std::vector<std::string> argv;
    if (!install_cmd.empty()) {
        exe = "/bin/sh";
        argv = {"-c", rendered};
    } else {
        std::string npm_exe;
        if (!resolveCommand("npm", env, npm_exe)) {
            for (const char* c : {"/usr/local/lib/node_v24/bin/npm", "/usr/local/bin/npm",
                                  "/usr/bin/npm"}) {
                struct stat st;
                if (stat(c, &st) == 0 && S_ISREG(st.st_mode) && access(c, X_OK) == 0) {
                    npm_exe = c;
                    break;
                }
            }
        }
        if (npm_exe.empty())
            return failJson("找不到 npm，无法安装（请在 env.PATH 中补上 node/npm 目录）");
        exe = npm_exe;
        std::string target = pkg + "@" + ver;
        argv = {"install", "--prefix", prefix, "--no-fund", "--no-audit", "--loglevel=error", target};
        args = target;
    }

    std::string out, errout, rerr;
    int code = -1;
    bool tout = false, trunc = false;
    long long t0 = nowMs();
    bool ok = runProcess(exe, argv, env, "", 290000, out, errout, code, tout, trunc, rerr);
    long long elapsed = nowMs() - t0;
    if (!ok) {
        std::string detail = tailText(out, errout, 500);
        return failJson(std::string(is_update ? "更新失败：" : "安装失败：") +
                        (rerr.empty() ? std::string("命令执行失败") : rerr) +
                        (detail.empty() ? "" : "；输出：" + detail));
    }

    // 安装后定位可执行文件：托管 bin 优先，其次 config 中 command
    std::string resolved;
    std::string mp = managedBinPath(agent, a);
    struct stat st;
    if (!mp.empty() && stat(mp.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
        access(mp.c_str(), X_OK) == 0) {
        resolved = mp;
    } else {
        std::map<std::string, std::string> env2;
        if (resolveAgentCommand(agent, a, env2, resolved)) {
            env = env2;
        } else {
            resolved.clear();
        }
    }
    if (resolved.empty())
        return failJson("安装命令成功，但没有找到可执行文件（可执行文件名：npm_bin 或 command）");

    std::string detected;
    {
        std::string vout, verr, vrerr;
        int vcode = -1;
        bool vtout = false, vtrunc = false;
        if (runProcess(resolved, {"--version"}, env, "", 5000, vout, verr, vcode, vtout, vtrunc,
                       vrerr)) {
            detected = firstLine(vout.empty() ? verr : vout, 120);
        } else if (!vout.empty()) {
            detected = firstLine(vout, 120);
        }
    }
    if (detected.empty() && !version.empty()) detected = version;

    a.command = resolved;
    a.managed = true;
    a.installed_path = resolved;
    a.installed_version = detected;
    a.installed_at = nowMs();
    {
        std::lock_guard<std::mutex> lk(g_mu);
        Config latest;
        std::string lerr;
        if (loadConfigLocked(latest, lerr)) {
            // 只回写安装相关字段，避免覆盖安装期间用户改的其他配置
            auto lit = latest.agents.find(agent);
            if (lit != latest.agents.end()) {
                lit->second.command = resolved;
                lit->second.managed = true;
                lit->second.installed_path = resolved;
                lit->second.installed_version = detected;
                lit->second.installed_at = a.installed_at;
                if (!saveConfigLocked(latest, lerr))
                    return failJson("保存安装状态失败：" + lerr);
            } else {
                latest.agents[agent] = a;
                if (!saveConfigLocked(latest, lerr))
                    return failJson("保存安装状态失败：" + lerr);
            }
        } else {
            return failJson("重新读取配置失败：" + lerr);
        }
    }

    json data;
    data["agent"] = agent;
    data["action"] = is_update ? "update" : "install";
    data["version"] = detected;
    data["path"] = resolved;
    data["package"] = pkg;
    data["elapsed_ms"] = elapsed;
    data["output"] = tailText(out, errout, 1000);
    data["truncated"] = trunc;
    data["text"] = (is_update ? "已更新 " : "已安装 ") + agent +
                   (detected.empty() ? "" : " " + detected) + "（" + resolved + "）";
    return okJson(data);
}

// ------------------------------------------------------------ deepseek-harness 会话历史
// dsh 把会话持久化在 $DSH_HOME/sessions/<路径转义>/<session-id>/session.v4.jsonl.zstd
// （多帧 zstd），投影缓存在 storages/session_projcache/sessions/<id>.json 里。插件内嵌
// 一段只依赖 Node 标准库的读取脚本（node -e）：list 只列 session- 前缀的根会话并截取
// 最近 100 个，get 只保留 user 文本与 assistant text 块（跳过 reasoning / tool-call），
// meta 取续聊必须使用的会话 cwd（dsh --session-id 要求与录制的 cwd 一致）。
const char* kSessionHelperJs = R"JSONJS('use strict';
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');
const os = require('os');

const agent = process.env.RT_SESS_AGENT || process.env.DSH_HELPER_AGENT || 'deepseek';
const mode = process.env.RT_SESS_MODE || process.env.DSH_HELPER_MODE || process.argv[3] || '';
const arg = process.env.RT_SESS_ARG || process.env.DSH_HELPER_ARG || process.argv[4] || '';
let home = process.env.RT_SESS_HOME || process.env.DSH_HELPER_HOME || process.argv[2] || '';
if (!home) {
  const uh = process.env.HOME || os.homedir();
  if (agent === 'kimi') home = process.env.KIMI_CODE_HOME || path.join(uh, '.kimi-code');
  else if (agent === 'codebuddy') home = process.env.CODEBUDDY_CONFIG_DIR || path.join(uh, '.codebuddy');
  else home = process.env.DSH_HOME || path.join(uh, '.dsh');
}

function out(o) { process.stdout.write(JSON.stringify(o)); }
function fail(msg) { out({ error: String(msg) }); process.exit(0); }

const ZSTD_MAGIC = 0xFD2FB528;

function scanFrames(buf) {
  const frames = [];
  let offset = 0;
  while (offset < buf.length) {
    const start = offset;
    if (buf.length - offset < 4) break;
    if (buf.readUInt32LE(offset) !== ZSTD_MAGIC) break;
    offset += 4;
    if (offset === buf.length) break;
    const desc = buf.readUInt8(offset++);
    const csFlag = desc >>> 6;
    const single = (desc & 32) !== 0;
    const csum = (desc & 4) !== 0;
    const dict = desc & 3;
    const dictBytes = dict === 3 ? 4 : dict;
    const csBytes = csFlag === 0 ? (single ? 1 : 0) : (1 << csFlag);
    const rest = (single ? 0 : 1) + dictBytes + csBytes;
    if (buf.length - offset < rest) break;
    offset += rest;
    let complete = false;
    for (;;) {
      if (buf.length - offset < 3) break;
      const bh = buf.readUIntLE(offset, 3);
      offset += 3;
      const last = (bh & 1) !== 0;
      const type = (bh >>> 1) & 3;
      const size = bh >>> 3;
      if (type === 3) break;
      const payload = type === 1 ? 1 : size;
      if (buf.length - offset < payload) break;
      offset += payload;
      if (last) { complete = true; break; }
    }
    if (!complete) break;
    if (csum) {
      if (buf.length - offset < 4) break;
      offset += 4;
    }
    frames.push([start, offset]);
  }
  return frames;
}

function parseLines(text, events) {
  for (const line of text.split('\n')) {
    const s = line.trim();
    if (!s) continue;
    try { events.push(JSON.parse(s)); } catch (_) {}
  }
}

function readEvents(file) {
  const buf = fs.readFileSync(file);
  const events = [];
  if (file.endsWith('.zstd')) {
    for (const [s, e] of scanFrames(buf)) {
      let text;
      try { text = zlib.zstdDecompressSync(buf.subarray(s, e)).toString('utf8'); } catch (_) { continue; }
      parseLines(text, events);
    }
  } else {
    parseLines(buf.toString('utf8'), events);
  }
  return events;
}

function logFile(dir) {
  let names;
  try { names = fs.readdirSync(dir); } catch (_) { return ''; }
  const cands = [];
  for (const n of names) {
    const m = /^session(?:\.v(\d+))?\.jsonl(\.zstd)?$/.exec(n);
    if (!m) continue;
    const f = path.join(dir, n);
    let mt = 0;
    try { mt = fs.statSync(f).mtimeMs; } catch (_) {}
    cands.push({ f, ver: m[1] ? Number(m[1]) : 0, mt });
  }
  if (!cands.length) return '';
  cands.sort((a, b) => (b.ver - a.ver) || (b.mt - a.mt));
  return cands[0].f;
}

function findSessionDir(sid) {
  if (!/^[A-Za-z0-9_-]{1,96}$/.test(sid)) return '';
  const root = path.join(home, 'sessions');
  let keys = [];
  try { keys = fs.readdirSync(root); } catch (_) { return ''; }
  for (const k of keys) {
    const d = path.join(root, k, sid);
    try {
      if (fs.statSync(d).isDirectory()) return d;
    } catch (_) {}
  }
  return '';
}

function textOfContent(content) {
  if (typeof content === 'string') return content.trim();
  if (!Array.isArray(content)) return '';
  const parts = [];
  for (const b of content) {
    if (!b || b.type !== 'text' || typeof b.text !== 'string') continue;
    if (b.text) parts.push(b.text);
  }
  return parts.join('\n').trim();
}

function summarize(events) {
  let header = {};
  let title = '';
  let model = '';
  let effort = '';
  let turns = 0;
  let lastTime = 0;
  const messages = [];
  let firstPrompt = '';
  for (const ev of events) {
    if (!ev || typeof ev !== 'object') continue;
    const t = ev.type;
    const d = ev.data || {};
    const tm = Number(ev.time) || 0;
    if (tm > lastTime) lastTime = tm;
    if (t === 'session') {
      header = ev;
      continue;
    }
    if (t === 'session/title') {
      if (typeof d.title === 'string' && d.title.trim()) title = d.title.trim();
      continue;
    }
    if (t === 'request/context') {
      if (typeof d.model === 'string' && d.model) model = d.model;
      continue;
    }
    if (t === 'request/header') {
      const cfg = d.header && d.header.config;
      if (cfg) {
        if (!model && typeof cfg.model === 'string') model = cfg.model;
        if (typeof cfg.reasoningEffort === 'string') effort = cfg.reasoningEffort;
      }
      continue;
    }
    if (t === 'turn/start') { turns += 1; continue; }
    if (t === 'user/message') {
      const src = d.source || {};
      if (src.kind !== 'user') continue;
      const text = textOfContent(d.content);
      if (!text) continue;
      if (!firstPrompt) firstPrompt = text;
      messages.push({ role: 'user', text, time: tm });
      continue;
    }
    if (t === 'assistant/message') {
      const msg = d.message || d;
      const text = textOfContent(msg.content);
      if (!text) continue;
      messages.push({ role: 'assistant', text, time: tm });
      continue;
    }
  }
  const created = Number(header.createdAt || header.created_at || 0);
  const cwd = String(header.cwd || '');
  if (!title) {
    const one = firstPrompt.replace(/\s+/g, ' ').trim();
    title = one.length > 60 ? one.slice(0, 60) + '…' : (one || '未命名会话');
  }
  return { header, created, cwd, title, model, effort, turns, lastTime, messages };
}

function cacheMeta(sid, sessionFile) {
  let mtime = 0;
  try { mtime = Math.floor(fs.statSync(sessionFile).mtimeMs); } catch (_) {}
  let c = null;
  try {
    const cp = path.join(home, 'storages', 'session_projcache', 'sessions', sid + '.json');
    c = JSON.parse(fs.readFileSync(cp, 'utf8')).record;
  } catch (_) {}
  const rows = (c && c.rows) || {};
  const val = (k) => rows[k] && rows[k].val;
  const ident = (c && c.identity) || {};
  const titleVal = val('title');
  const titleInput = val('titleInput');
  const meta = val('sessionListMetadata');
  const modelVal = val('modelSelection');
  const stats = val('sessionStats');
  const ctx = val('contextPressure');
  let title = typeof titleVal === 'string' ? titleVal.trim() : '';
  let cwd = String(ident.cwd || '');
  let created = Number(ident.createdAt || 0);
  let updated = Number(meta && meta.lastPromptAt) || mtime;
  let model = '';
  let effort = '';
  if (modelVal && modelVal.lastUsed) {
    model = String(modelVal.lastUsed.model || '');
    effort = String(modelVal.lastUsed.reasoningEffort || '');
  }
  let turns = Number(stats && stats.turns) || 0;
  let fallback = null;
  if (!title || !cwd || !created) {
    const events = readEvents(sessionFile);
    fallback = summarize(events);
    if (!title) title = fallback.title;
    if (!cwd) cwd = fallback.cwd;
    if (!created) created = fallback.created;
    if (!updated || updated < fallback.lastTime) updated = fallback.lastTime || mtime;
    if (!model) model = fallback.model;
    if (!effort) effort = fallback.effort;
    if (!turns) turns = fallback.turns;
    if (!titleInput && !fallback.messages.length) title = title || '未命名会话';
  }
  if (!updated) updated = mtime;
  return { id: sid, title: title || '未命名会话', cwd, workspace: path.basename(cwd || ''), model, reasoning_effort: effort, created_at: created, updated_at: updated, turns: turns || (fallback ? fallback.messages.filter(m => m.role === 'user').length : 0) };
}

function doList() {
  const limit = Math.max(1, Math.min(100, Number(arg) || 100));
  const root = path.join(home, 'sessions');
  const items = [];
  let keys = [];
  try { keys = fs.readdirSync(root); } catch (_) { keys = []; }
  for (const k of keys) {
    const kd = path.join(root, k);
    let ids = [];
    try { if (!fs.statSync(kd).isDirectory()) continue; ids = fs.readdirSync(kd); } catch (_) { continue; }
    for (const id of ids) {
      if (!id.startsWith('session-') || !/^[A-Za-z0-9_-]{1,96}$/.test(id)) continue;
      const dir = path.join(kd, id);
      let isDir = false;
      try { isDir = fs.statSync(dir).isDirectory(); } catch (_) {}
      if (!isDir) continue;
      const f = logFile(dir);
      if (!f) continue;
      try { items.push(cacheMeta(id, f)); } catch (_) {}
    }
  }
  items.sort((a, b) => (b.updated_at - a.updated_at) || (b.created_at - a.created_at));
  const total = items.length;
  out({ items: items.slice(0, limit), total, limit });
}

function doMeta(sid) {
  const dir = findSessionDir(sid);
  if (!dir) return fail('会话不存在或已删除：' + sid);
  const f = logFile(dir);
  if (!f) return fail('会话文件不存在：' + sid);
  out(cacheMeta(sid, f));
}

function doGet(sid) {
  const dir = findSessionDir(sid);
  if (!dir) return fail('会话不存在或已删除：' + sid);
  const f = logFile(dir);
  if (!f) return fail('会话文件不存在：' + sid);
  let mtime = 0;
  try { mtime = Math.floor(fs.statSync(f).mtimeMs); } catch (_) {}
  const events = readEvents(f);
  if (!events.length) return fail('会话内容为空或无法解析：' + sid);
  const sm = summarize(events);
  let updated = sm.lastTime || mtime;
  if (mtime > updated) updated = mtime;
  const totalMsgs = sm.messages.length;
  const MAX_MSGS = 80, MAX_BYTES = 110000, MAX_TEXT = 16000;
  const kept = [];
  let bytes = 0;
  for (let i = sm.messages.length - 1; i >= 0 && kept.length < MAX_MSGS; i--) {
    let m = sm.messages[i];
    let text = m.text;
    if (Buffer.byteLength(text, 'utf8') > MAX_TEXT) text = text.slice(0, MAX_TEXT) + '\n…（已截断）';
    const b = Buffer.byteLength(text, 'utf8') + 80;
    if (kept.length && bytes + b > MAX_BYTES) break;
    kept.push({ role: m.role, text, time: m.time });
    bytes += b;
    if (bytes >= MAX_BYTES) break;
  }
  kept.reverse();
  out({
    session_id: sm.header.id || sid,
    title: sm.title,
    cwd: sm.cwd,
    workspace: path.basename(sm.cwd || ''),
    model: sm.model,
    reasoning_effort: sm.effort,
    created_at: sm.created,
    updated_at: updated,
    turns: sm.turns || sm.messages.filter(m => m.role === 'user').length,
    messages: kept,
    total_messages: totalMsgs,
    truncated: kept.length < totalMsgs,
  });
}


function readdirSafe(p) {
  try { return fs.readdirSync(p); } catch (_) { return []; }
}
function statSafe(p) {
  try { return fs.statSync(p); } catch (_) { return null; }
}
function oneLine(s) {
  return String(s || '').replace(/\s+/g, ' ').trim();
}
function shortTitle(s) {
  const t = oneLine(s);
  return t.length > 60 ? t.slice(0, 60) + '…' : t;
}
function textOfTyped(content, types) {
  if (typeof content === 'string') return content.trim();
  if (!Array.isArray(content)) return '';
  const parts = [];
  for (const b of content) {
    if (!b || typeof b !== 'object') continue;
    if (types && types.indexOf(b.type) < 0) continue;
    if (typeof b.text === 'string' && b.text) parts.push(b.text);
  }
  return parts.join('\n').trim();
}
function readHeadText(file, bytes) {
  const st = statSafe(file);
  if (!st || !st.isFile()) return '';
  const n = Math.min(st.size, bytes || 262144);
  if (n <= 0) return '';
  const buf = Buffer.alloc(n);
  const fd = fs.openSync(file, 'r');
  try { fs.readSync(fd, buf, 0, n, 0); } finally { fs.closeSync(fd); }
  return buf.toString('utf8');
}
function scanTailLines(file, onLine, shouldStop) {
  const fd = fs.openSync(file, 'r');
  try {
    const st = fs.fstatSync(fd);
    let pos = st.size;
    let carry = Buffer.alloc(0);
    const CHUNK = 256 * 1024;
    while (pos > 0) {
      const start = Math.max(0, pos - CHUNK);
      const len = pos - start;
      const chunk = Buffer.alloc(len);
      fs.readSync(fd, chunk, 0, len, start);
      const buf = carry.length ? Buffer.concat([chunk, carry]) : chunk;
      let body;
      if (start > 0) {
        const firstNl = buf.indexOf(10);
        if (firstNl < 0) { carry = buf; pos = start; continue; }
        carry = Buffer.from(buf.subarray(0, firstNl));
        body = buf.subarray(firstNl + 1);
      } else {
        carry = Buffer.alloc(0);
        body = buf;
      }
      const lines = body.toString('utf8').split('\n');
      for (let i = lines.length - 1; i >= 0; i--) {
        const line = lines[i].trim();
        if (!line) continue;
        let ev;
        try { ev = JSON.parse(line); } catch (_) { continue; }
        if (!ev || typeof ev !== 'object') continue;
        if (onLine(ev) === true) return;
        if (shouldStop && shouldStop()) return;
      }
      pos = start;
    }
  } finally {
    fs.closeSync(fd);
  }
}

// ---------------------------------------------------------------- codebuddy-code
// 会话日志在 <CODEBUDDY_CONFIG_DIR|~/.codebuddy>/projects/<encoded-cwd>/<sid>.jsonl，
// 单文件可能接近 1GB。列表只读文件头部取元数据，消息读取从文件尾部按块倒序扫描。
function cbHeadInfo(file) {
  const head = readHeadText(file, 262144);
  const lines = head.split('\n');
  if (head.length >= 262144) lines.pop();
  let sid = '';
  let title = '';
  let cwd = '';
  let model = '';
  let firstPrompt = '';
  let created = 0;
  let updated = 0;
  let userCount = 0;
  for (const line of lines) {
    const t = line.trim();
    if (!t || t[0] !== '{') continue;
    let ev;
    try { ev = JSON.parse(t); } catch (_) { continue; }
    if (!ev || typeof ev !== 'object') continue;
    const ts = Number(ev.timestamp) || 0;
    if (ts) {
      if (!created || ts < created) created = ts;
      if (ts > updated) updated = ts;
    }
    if (!sid && typeof ev.sessionId === 'string' && ev.sessionId) sid = ev.sessionId;
    if (ev.type === 'session-meta') {
      const meta = ev.meta || {};
      const arr = meta['codebuddy.ai/sessionTitle'];
      if (Array.isArray(arr)) {
        for (const it of arr) {
          if (it && typeof it.aiTitle === 'string' && it.aiTitle.trim()) title = it.aiTitle.trim();
        }
      }
    } else if (ev.type === 'ai-title') {
      if (typeof ev.aiTitle === 'string' && ev.aiTitle.trim()) title = ev.aiTitle.trim();
      if (typeof ev.cwd === 'string' && ev.cwd) cwd = ev.cwd;
    } else if (typeof ev.cwd === 'string' && ev.cwd && !cwd) {
      cwd = ev.cwd;
    }
    if (ev.type === 'message') {
      if (ev.role === 'user') {
        const text = textOfTyped(ev.content, ['input_text', 'text']);
        if (text && !/^<system-reminder>/i.test(text)) {
          if (!firstPrompt) firstPrompt = text;
          userCount++;
        }
      } else if (ev.role === 'assistant') {
        const m = ev.providerData && ev.providerData.model;
        if (typeof m === 'string' && m) model = m;
      }
    }
  }
  if (!title) title = shortTitle(firstPrompt) || '未命名会话';
  return {
    id: sid || path.basename(file, '.jsonl'),
    title: title,
    cwd: cwd,
    workspace: path.basename(cwd || ''),
    model: model,
    reasoning_effort: '',
    created_at: created,
    updated_at: updated,
    turns: userCount
  };
}
function cbFindFile(sid) {
  if (!/^[A-Za-z0-9_-]{1,96}$/.test(sid)) return '';
  const root = path.join(home, 'projects');
  for (const d of readdirSafe(root)) {
    const f = path.join(root, d, sid + '.jsonl');
    const st = statSafe(f);
    if (st && st.isFile()) return f;
  }
  return '';
}
function cbList() {
  const limit = Math.max(1, Math.min(100, Number(arg) || 100));
  const root = path.join(home, 'projects');
  const files = [];
  for (const d of readdirSafe(root)) {
    const dd = path.join(root, d);
    const dst = statSafe(dd);
    if (!dst || !dst.isDirectory()) continue;
    for (const n of readdirSafe(dd)) {
      if (!n.endsWith('.jsonl')) continue;
      const id = n.slice(0, -6);
      if (!/^[A-Za-z0-9_-]{1,96}$/.test(id)) continue;
      const f = path.join(dd, n);
      const st = statSafe(f);
      if (!st || !st.isFile() || st.size < 2) continue;
      files.push({ f: f, id: id, mt: st.mtimeMs });
    }
  }
  files.sort((a, b) => b.mt - a.mt);
  const total = files.length;
  const items = [];
  for (const x of files.slice(0, limit)) {
    try {
      const info = cbHeadInfo(x.f);
      info.id = x.id;
      info.updated_at = Math.floor(x.mt);
      items.push(info);
    } catch (_) {
      items.push({ id: x.id, title: '未命名会话', cwd: '', workspace: '', model: '', reasoning_effort: '', created_at: 0, updated_at: Math.floor(x.mt), turns: 0 });
    }
  }
  out({ items: items, total: total, limit: limit });
}
function cbMetaRead(f, sid) {
  const info = cbHeadInfo(f);
  info.id = sid;
  const st = statSafe(f);
  if (st) info.updated_at = Math.floor(st.mtimeMs);
  return info;
}
function cbMeta(sid) {
  const f = cbFindFile(sid);
  if (!f) return fail('会话不存在或已删除：' + sid);
  out(cbMetaRead(f, sid));
}
function cbGet(sid) {
  const f = cbFindFile(sid);
  if (!f) return fail('会话不存在或已删除：' + sid);
  const info = cbHeadInfo(f);
  info.id = sid;
  const MAX_MSGS = 80, MAX_BYTES = 110000, MAX_TEXT = 16000;
  const rev = [];
  let bytes = 0;
  let truncated = false;
  scanTailLines(f, (ev) => {
    if (ev.type !== 'message') return false;
    const role = ev.role === 'assistant' ? 'assistant' : (ev.role === 'user' ? 'user' : '');
    if (!role) return false;
    const types = role === 'assistant' ? ['output_text', 'text'] : ['input_text', 'text'];
    let text = textOfTyped(ev.content, types);
    if (!text) return false;
    if (role === 'user' && /^<system-reminder>/i.test(text)) return false;
    if (rev.length >= MAX_MSGS) { truncated = true; return true; }
    if (bytes > 0 && bytes + Buffer.byteLength(text, 'utf8') + 80 > MAX_BYTES) { truncated = true; return true; }
    if (Buffer.byteLength(text, 'utf8') > MAX_TEXT) text = text.slice(0, MAX_TEXT) + '\n…（已截断）';
    rev.push({ role: role, text: text, time: Number(ev.timestamp) || 0 });
    bytes += Buffer.byteLength(text, 'utf8') + 80;
    if (role === 'assistant' && !info.model && ev.providerData && typeof ev.providerData.model === 'string') info.model = ev.providerData.model;
    return false;
  });
  rev.reverse();
  const st = statSafe(f);
  const mtime = st ? Math.floor(st.mtimeMs) : 0;
  let updated = Math.max(mtime, info.updated_at || 0);
  let userCount = 0;
  for (const m of rev) if (m.role === 'user') userCount++;
  out({
    session_id: sid,
    title: info.title,
    cwd: info.cwd,
    workspace: path.basename(info.cwd || ''),
    model: info.model || '',
    reasoning_effort: '',
    created_at: info.created_at || 0,
    updated_at: updated,
    turns: userCount || info.turns || 0,
    messages: rev,
    total_messages: rev.length,
    truncated: truncated
  });
}

// ---------------------------------------------------------------- kimi-code
// 会话在 <KIMI_CODE_HOME|~/.kimi-code>/sessions/<wd>/<session_id>/：
// state.json 存标题/工作目录/时间，agents/main/wire.jsonl 存消息事件。
function kimiFindDir(sid) {
  if (!/^[A-Za-z0-9_-]{1,96}$/.test(sid)) return '';
  const root = path.join(home, 'sessions');
  for (const k of readdirSafe(root)) {
    const d = path.join(root, k, sid);
    const st = statSafe(d);
    if (st && st.isDirectory() && statSafe(path.join(d, 'state.json'))) return d;
  }
  return '';
}
function kimiState(dir) {
  try { return JSON.parse(fs.readFileSync(path.join(dir, 'state.json'), 'utf8')); } catch (_) { return null; }
}
function kimiInfo(dir, state, mtime) {
  const id = String(state.id || path.basename(dir));
  const cwd = String(state.cwd || '');
  let title = String(state.title || '').trim();
  if (!title) title = shortTitle(state.lastPrompt) || '未命名会话';
  let model = '', effort = '', perm = '';
  const wire = path.join(dir, 'agents', 'main', 'wire.jsonl');
  const head = readHeadText(wire, 262144).split('\n');
  for (const line of head) {
    const t = line.trim();
    if (!t || t[0] !== '{') continue;
    let ev;
    try { ev = JSON.parse(t); } catch (_) { continue; }
    if (!ev || typeof ev !== 'object') continue;
    if (ev.type === 'profile.bind') {
      if (typeof ev.modelAlias === 'string' && ev.modelAlias) model = ev.modelAlias;
      if (typeof ev.thinkingEffort === 'string' && ev.thinkingEffort) effort = ev.thinkingEffort;
    } else if (ev.type === 'permission.set_mode') {
      if (typeof ev.mode === 'string' && ev.mode) perm = ev.mode;
    }
  }
  const updated = Number(state.updatedAt) || mtime || 0;
  return {
    id: id,
    title: title,
    cwd: cwd,
    workspace: path.basename(cwd || ''),
    model: model,
    reasoning_effort: effort,
    permission_mode: perm,
    created_at: Number(state.createdAt) || 0,
    updated_at: updated,
    turns: 0
  };
}
function kimiList() {
  const limit = Math.max(1, Math.min(100, Number(arg) || 100));
  const root = path.join(home, 'sessions');
  const items = [];
  let total = 0;
  for (const k of readdirSafe(root)) {
    const kd = path.join(root, k);
    const kst = statSafe(kd);
    if (!kst || !kst.isDirectory()) continue;
    for (const id of readdirSafe(kd)) {
      if (!/^[A-Za-z0-9_-]{1,96}$/.test(id)) continue;
      const dir = path.join(kd, id);
      const dst = statSafe(dir);
      if (!dst || !dst.isDirectory()) continue;
      const state = kimiState(dir);
      if (!state) continue;
      if (state.archived === true) continue;
      total++;
      if (items.length >= limit) continue;
      try { items.push(kimiInfo(dir, state, Math.floor(dst.mtimeMs))); } catch (_) {}
    }
  }
  items.sort((a, b) => (b.updated_at - a.updated_at) || (b.created_at - a.created_at));
  out({ items: items.slice(0, limit), total: total, limit: limit });
}
function kimiMeta(sid) {
  const dir = kimiFindDir(sid);
  if (!dir) return fail('会话不存在或已删除：' + sid);
  const state = kimiState(dir);
  if (!state) return fail('会话状态文件无法读取：' + sid);
  const st = statSafe(dir);
  out(kimiInfo(dir, state, st ? Math.floor(st.mtimeMs) : 0));
}
function kimiGet(sid) {
  const dir = kimiFindDir(sid);
  if (!dir) return fail('会话不存在或已删除：' + sid);
  const state = kimiState(dir);
  if (!state) return fail('会话状态文件无法读取：' + sid);
  const st = statSafe(dir);
  const info = kimiInfo(dir, state, st ? Math.floor(st.mtimeMs) : 0);
  let wire = path.join(dir, 'agents', 'main', 'wire.jsonl');
  if (state.agents && state.agents.main && typeof state.agents.main.homedir === 'string' && state.agents.main.homedir) {
    const w2 = path.join(state.agents.main.homedir, 'wire.jsonl');
    if (statSafe(w2)) wire = w2;
  }
  const MAX_MSGS = 80, MAX_BYTES = 110000, MAX_TEXT = 16000;
  const rev = [];
  let bytes = 0;
  let truncated = false;
  if (statSafe(wire)) {
    scanTailLines(wire, (ev) => {
      if (ev.type !== 'agent.message.appended') return false;
      const wrap = ev.message || {};
      const msg = wrap.message || {};
      const meta = wrap.meta || {};
      const role = msg.role;
      if (role !== 'user' && role !== 'assistant') return false;
      if (role === 'user') {
        if (meta.source && meta.source !== 'input') return false;
      } else if (role === 'assistant') {
        if (meta.source && meta.source !== 'llm') return false;
      }
      let text = textOfTyped(msg.content, ['text']);
      if (!text) return false;
      if (role === 'user' && (/^<system-reminder>/i.test(text) || text.indexOf('<system-reminder>') === 0)) return false;
      if (rev.length >= MAX_MSGS) { truncated = true; return true; }
      if (bytes > 0 && bytes + Buffer.byteLength(text, 'utf8') + 80 > MAX_BYTES) { truncated = true; return true; }
      if (Buffer.byteLength(text, 'utf8') > MAX_TEXT) text = text.slice(0, MAX_TEXT) + '\n…（已截断）';
      rev.push({ role: role, text: text, time: Number(ev.time) || 0 });
      bytes += Buffer.byteLength(text, 'utf8') + 80;
      return false;
    });
  }
  rev.reverse();
  let userCount = 0;
  for (const m of rev) if (m.role === 'user') userCount++;
  out({
    session_id: sid,
    title: info.title,
    cwd: info.cwd,
    workspace: path.basename(info.cwd || ''),
    model: info.model || '',
    reasoning_effort: info.reasoning_effort || '',
    permission_mode: info.permission_mode || '',
    created_at: info.created_at || 0,
    updated_at: info.updated_at || 0,
    turns: userCount || info.turns || 0,
    messages: rev,
    total_messages: rev.length,
    truncated: truncated
  });
}

function main() {
  if (!home) return fail('缺少会话目录');
  if (mode === 'list') {
    if (agent === 'deepseek') doList();
    else if (agent === 'codebuddy') cbList();
    else if (agent === 'kimi') kimiList();
    else fail('不支持的 Agent：' + agent);
  } else if (mode === 'meta') {
    if (agent === 'deepseek') doMeta(arg);
    else if (agent === 'codebuddy') cbMeta(arg);
    else if (agent === 'kimi') kimiMeta(arg);
    else fail('不支持的 Agent：' + agent);
  } else if (mode === 'get') {
    if (agent === 'deepseek') doGet(arg);
    else if (agent === 'codebuddy') cbGet(arg);
    else if (agent === 'kimi') kimiGet(arg);
    else fail('不支持的 Agent：' + agent);
  } else return fail('未知模式：' + mode);
}
try {
  main();
} catch (e) {
  fail((e && e.message) || String(e));
}
)JSONJS";

bool sessionIdOk(const std::string& s) {
    if (s.empty() || s.size() > 96) return false;
    for (unsigned char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              c == '_' || c == '-'))
            return false;
    }
    return true;
}

bool runSessionHelper(const std::string& agent, const std::string& mode, const std::string& arg,
                      const AgentCfg& a, json& out, std::string& err) {
    if (g_data_dir.empty() && agent == "deepseek") {
        err = "插件数据目录未初始化";
        return false;
    }
    std::map<std::string, std::string> env = agentEnv(agent, a);
    std::string node = findToolPath("node", env);
    if (node.empty()) {
        err = "找不到 node 可执行文件，无法读取会话历史";
        return false;
    }
    std::string home;
    if (agent == "deepseek") {
        home = g_data_dir + "/agents/deepseek/home";
    } else if (agent == "kimi") {
        bool managed = !a.api_key.empty() || !a.base_url.empty() || !a.reasoning_effort.empty();
        if (managed && !g_data_dir.empty()) {
            home = g_data_dir + "/agents/kimi/home";
        } else {
            auto it = env.find("KIMI_CODE_HOME");
            if (it != env.end()) home = it->second;
        }
    } else if (agent == "codebuddy") {
        auto it = env.find("CODEBUDDY_CONFIG_DIR");
        if (it != env.end()) home = it->second;
    }
    if (!home.empty()) env["RT_SESS_HOME"] = home;
    env["RT_SESS_AGENT"] = agent;
    env["RT_SESS_MODE"] = mode;
    env["RT_SESS_ARG"] = arg;
    std::string raw, errout, rerr;
    int code = -1;
    bool tout = false, trunc = false;
    bool ok = runProcess(node, {"-e", kSessionHelperJs}, env, "", 30000, raw, errout, code,
                         tout, trunc, rerr);
    if (!ok) {
        err = rerr.empty() ? "会话读取失败" : rerr;
        return false;
    }
    json doc = json::parse(trimCopy(raw), nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        err = "会话数据解析失败";
        return false;
    }
    if (doc.contains("error") && doc["error"].is_string()) {
        err = doc["error"].get<std::string>();
        return false;
    }
    out = doc;
    return true;
}

std::string dshErrorFromOutput(const std::string& raw) {
    std::string s = stripAnsi(raw);
    size_t pos = 0;
    std::string last;
    while (pos <= s.size()) {
        size_t nl = s.find('\n', pos);
        std::string line = trimCopy(s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
        if (nl == std::string::npos) pos = s.size() + 1;
        else pos = nl + 1;
        if (line.empty() || line[0] != '{') continue;
        json j = json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        std::string type = j.value("type", std::string());
        if (type != "error") continue;
        if (j.contains("message") && j["message"].is_string()) last = j["message"].get<std::string>();
        else if (j.contains("error") && j["error"].is_string()) last = j["error"].get<std::string>();
        else if (j.contains("text") && j["text"].is_string()) last = j["text"].get<std::string>();
    }
    return trimCopy(last);
}

// 解析 dsh --json 的 NDJSON 事件：session 事件拿新会话 sessionId，
// final 事件的 text 是最终答复（否则拼 text 事件）。
bool parseDshJsonOutput(const std::string& raw, std::string& reply, std::string& session_id) {
    std::string s = stripAnsi(raw);
    size_t pos = 0;
    bool saw_dsh = false;
    std::string acc, final_text;
    while (pos <= s.size()) {
        size_t nl = s.find('\n', pos);
        std::string line = trimCopy(s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
        if (nl == std::string::npos) pos = s.size() + 1;
        else pos = nl + 1;
        if (line.empty() || line[0] != '{') continue;
        json j = json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        std::string type = j.value("type", std::string());
        if (type == "session") {
            saw_dsh = true;
            if (j.contains("sessionId") && j["sessionId"].is_string())
                session_id = j["sessionId"].get<std::string>();
        } else if (type == "status") {
            saw_dsh = true;
        } else if (type == "text") {
            saw_dsh = true;
            if (j.contains("text") && j["text"].is_string())
                acc += j["text"].get<std::string>();
        } else if (type == "final") {
            saw_dsh = true;
            if (j.contains("text") && j["text"].is_string())
                final_text = j["text"].get<std::string>();
        } else if (type == "error") {
            saw_dsh = true;
        }
    }
    if (!saw_dsh) return false;
    reply = !final_text.empty() ? final_text : acc;
    return true;
}

// codebuddy-code --output-format json：单行 result 对象带 session_id 与 result 文本。
bool parseCodebuddyJsonOutput(const std::string& raw, std::string& reply,
                              std::string& session_id, std::string& err) {
    std::string s = stripAnsi(raw);
    size_t pos = 0;
    bool found = false;
    while (pos <= s.size()) {
        size_t nl = s.find('\n', pos);
        std::string line = trimCopy(s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
        if (nl == std::string::npos) pos = s.size() + 1;
        else pos = nl + 1;
        if (line.empty() || line[0] != '{') continue;
        json j = json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        if (j.value("type", std::string()) != "result") continue;
        found = true;
        if (j.contains("session_id") && j["session_id"].is_string())
            session_id = j["session_id"].get<std::string>();
        if (j.contains("result") && j["result"].is_string())
            reply = j["result"].get<std::string>();
        bool is_err = j.value("is_error", false);
        std::string msg;
        auto pick = [&](const json& arr) {
            if (!arr.is_array()) return;
            for (const auto& it : arr) {
                std::string t;
                if (it.is_string()) t = it.get<std::string>();
                else if (it.is_object()) {
                    if (it.contains("message") && it["message"].is_string())
                        t = it["message"].get<std::string>();
                    else if (it.contains("details") && it["details"].is_string())
                        t = it["details"].get<std::string>();
                }
                if (!t.empty()) {
                    if (!msg.empty()) msg += "; ";
                    msg += t;
                }
            }
        };
        if (j.contains("errors")) pick(j["errors"]);
        if (msg.empty() && j.contains("errors_info")) pick(j["errors_info"]);
        if (is_err || !msg.empty()) {
            if (msg.empty()) msg = reply.empty() ? "CodeBuddy 执行失败" : reply;
            err = msg;
        }
    }
    return found;
}

// kimi --output-format stream-json：meta.resume_hint 带 session_id，assistant 行带最终文本。
bool parseKimiJsonOutput(const std::string& raw, std::string& reply,
                         std::string& session_id, std::string& err) {
    std::string s = stripAnsi(raw);
    size_t pos = 0;
    bool saw = false;
    std::string last_assistant;
    while (pos <= s.size()) {
        size_t nl = s.find('\n', pos);
        std::string line = trimCopy(s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
        if (nl == std::string::npos) pos = s.size() + 1;
        else pos = nl + 1;
        if (line.empty() || line[0] != '{') continue;
        json j = json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        std::string type = j.value("type", std::string());
        std::string role = j.value("role", std::string());
        if (role == "meta" && type == "session.resume_hint") {
            saw = true;
            if (j.contains("session_id") && j["session_id"].is_string())
                session_id = j["session_id"].get<std::string>();
        } else if (type == "error") {
            saw = true;
            std::string m = j.value("message", std::string());
            if (m.empty()) m = j.value("error", std::string());
            if (m.empty()) m = "Kimi 执行失败";
            std::string code = j.value("code", std::string());
            if (!code.empty()) m += " (" + code + ")";
            err = m;
        } else if (role == "assistant") {
            saw = true;
            std::string text;
            if (j.contains("content")) {
                if (j["content"].is_string()) text = j["content"].get<std::string>();
                else if (j["content"].is_array()) {
                    std::string acc;
                    for (const auto& b : j["content"]) {
                        if (b.is_object() && b.value("type", std::string()) == "text" &&
                            b.contains("text") && b["text"].is_string()) {
                            if (!acc.empty()) acc += "\n";
                            acc += b["text"].get<std::string>();
                        }
                    }
                    text = acc;
                }
            }
            if (!trimCopy(text).empty()) last_assistant = text;
        } else if (role == "meta" || role == "tool") {
            saw = true;
        }
    }
    reply = last_assistant;
    return saw;
}

// 统一会话工作台运行时参数：codebuddy 输出 json 并去掉禁用持久化参数；
// kimi 输出 stream-json 并用 {extra} 把模型/权限/续聊参数放在 --prompt 之前。
void normalizeHarnessArgs(const std::string& agent, AgentCfg& ac,
                          std::vector<std::string>& extra) {
    if (agent == "codebuddy") {
        std::vector<std::string> out;
        bool had_fmt = false;
        for (size_t i = 0; i < ac.args.size(); ++i) {
            const std::string& s = ac.args[i];
            if (s == "--no-session-persistence") continue;
            if (s == "--output-format" && i + 1 < ac.args.size()) {
                out.push_back(s);
                out.push_back("json");
                ++i;
                had_fmt = true;
                continue;
            }
            if (s.rfind("--output-format=", 0) == 0) {
                out.push_back("--output-format=json");
                had_fmt = true;
                continue;
            }
            out.push_back(s);
        }
        ac.args = out;
        if (!had_fmt) {
            extra.push_back("--output-format");
            extra.push_back("json");
        }
    } else if (agent == "kimi") {
        std::vector<std::string> kept;
        for (size_t i = 0; i < ac.args.size(); ++i) {
            const std::string& s = ac.args[i];
            if (s == "--output-format" && i + 1 < ac.args.size()) {
                ++i;
                continue;
            }
            if (s.rfind("--output-format=", 0) == 0) continue;
            if ((s == "--prompt" || s == "-p") && i + 1 < ac.args.size() &&
                ac.args[i + 1] == "{prompt}") {
                ++i;
                continue;
            }
            if (s == "{prompt}" || s == "{extra}") continue;
            kept.push_back(s);
        }
        std::vector<std::string> out;
        out.push_back("{extra}");
        for (const auto& s : kept) out.push_back(s);
        out.push_back("--output-format");
        out.push_back("stream-json");
        out.push_back("--prompt");
        out.push_back("{prompt}");
        ac.args = out;
    }
}

json doSessions(const json& p) {
    std::string agent = optAgentParam(p);
    if (agent.empty()) agent = "deepseek";
    if (agent != "deepseek" && agent != "codebuddy" && agent != "kimi")
        return failJson("仅 codebuddy / kimi / deepseek 支持会话历史");
    Config cfg;
    std::string e;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!loadConfigLocked(cfg, e)) return failJson(e);
    }
    AgentCfg a;
    auto it = cfg.agents.find(agent);
    if (it != cfg.agents.end()) a = it->second;
    long long lim = 0;
    bool h = false;
    if (!optInt(p, "limit", lim, h, e)) return failJson(e);
    if (!h || lim <= 0) lim = 100;
    if (lim > 100) lim = 100;
    json doc;
    if (!runSessionHelper(agent, "list", std::to_string(lim), a, doc, e)) return failJson(e);
    doc["agent"] = agent;
    doc["limit"] = lim;
    return okJson(doc);
}

json doSessionGet(const json& p) {
    std::string agent = optAgentParam(p);
    if (agent.empty()) agent = "deepseek";
    if (agent != "deepseek" && agent != "codebuddy" && agent != "kimi")
        return failJson("仅 codebuddy / kimi / deepseek 支持会话历史");
    std::string sid;
    bool hs = false;
    std::string e;
    if (!optStr(p, "session_id", sid, hs, e)) return failJson(e);
    sid = trimCopy(sid);
    if (!hs || sid.empty()) return failJson("缺少 session_id");
    if (!sessionIdOk(sid)) return failJson("session_id 不合法");
    Config cfg;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!loadConfigLocked(cfg, e)) return failJson(e);
    }
    AgentCfg a;
    auto it = cfg.agents.find(agent);
    if (it != cfg.agents.end()) a = it->second;
    json doc;
    if (!runSessionHelper(agent, "get", sid, a, doc, e)) return failJson(e);
    doc["agent"] = agent;
    return okJson(doc);
}

struct RunPlan {
    std::string agent;
    std::string model;
    std::string mode;            // 工作模式（生效值；与权限无关）
    std::string prompt;
    std::string session_id;
    bool dsh_sdk = false;        // deepseek 走 dsh --profile sdk-preset JSON-RPC
    std::string dsh_patch_path;  // 本次运行生成的 --patch，结束后清理
    bool sess_agent = false;
    std::string run_workdir;
    std::string resolved;
    std::map<std::string, std::string> env;
    std::vector<std::string> args;
    AgentCfg aeff;
    size_t max_output_bytes = kDefaultMaxOutputBytes;
    int timeout_ms = kDefaultTimeoutMs;
};

bool buildRunPlan(const json& p, int max_timeout_ms, bool async_mode, RunPlan& plan, std::string& err) {
    err.clear();
    std::string prompt;
    bool hp = false;
    if (!optStr(p, "prompt", prompt, hp, err)) return false;
    if (!hp || trimCopy(prompt).empty()) {
        err = "缺少 prompt";
        return false;
    }
    if (prompt.size() > kMaxPromptBytes) {
        err = "提示词过长（最大 256KB）";
        return false;
    }

    Config cfg;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!loadConfigLocked(cfg, err)) return false;
    }

    std::string agent;
    bool ha = false;
    if (!optStr(p, "agent", agent, ha, err)) return false;
    agent = trimCopy(agent);
    if (agent.empty()) agent = cfg.default_agent;
    auto ait = cfg.agents.find(agent);
    if (ait == cfg.agents.end()) {
        std::string names;
        for (const auto& kv : cfg.agents) {
            if (!names.empty()) names += ", ";
            names += kv.first;
        }
        err = "未知的 agent: " + clampUtf8(agent, 60) + "（可用：" + names + "）";
        return false;
    }
    const AgentCfg& a = ait->second;
    if (trimCopy(a.command).empty()) {
        err = "agent " + agent + " 还没有配置 command";
        return false;
    }
    const bool sess_agent = (agent == "deepseek" || agent == "codebuddy" || agent == "kimi");

    std::string model;
    bool hm = false;
    if (!optStr(p, "model", model, hm, err)) return false;
    model = trimCopy(model);
    if (model == "__default__") model.clear();
    if (model.empty()) model = a.model;

    std::string session_id;
    bool hsid = false;
    if (!optStr(p, "session_id", session_id, hsid, err)) return false;
    session_id = trimCopy(session_id);
    if (!session_id.empty()) {
        if (!sessionIdOk(session_id)) {
            err = "session_id 不合法（仅允许字母/数字/_/-，最长 96）";
            return false;
        }
        if (!sess_agent) {
            err = "agent " + agent + " 不支持按 session_id 续聊";
            return false;
        }
    }

    std::string effort_in, perm_in, mode_in;
    bool heff = false, hperm = false, hmode = false;
    if (!optStr(p, "reasoning_effort", effort_in, heff, err)) return false;
    if (!optStr(p, "permission_mode", perm_in, hperm, err)) return false;
    if (!optStr(p, "mode", mode_in, hmode, err)) return false;
    effort_in = trimCopy(effort_in);
    perm_in = trimCopy(perm_in);
    mode_in = trimCopy(mode_in);
    if (effort_in == "__default__") effort_in.clear();
    if (perm_in == "__default__" || perm_in == "default") perm_in.clear();
    if (mode_in == "__default__" || mode_in == "default") mode_in.clear();
    if (!effort_in.empty() && !validEffortValue(agent, effort_in)) {
        err = "reasoning_effort 不支持该值: " + clampUtf8(effort_in, 40);
        return false;
    }
    // 工作模式与执行权限是两个独立维度：各自校验、各自生效，不再互相别名或冲突。
    if (!mode_in.empty() && !validModeValue(agent, mode_in)) {
        err = "mode 不支持该值: " + clampUtf8(mode_in, 40);
        return false;
    }
    if (!perm_in.empty() && !validPermissionValue(agent, perm_in)) {
        err = "permission_mode 不支持该值: " + clampUtf8(perm_in, 40);
        return false;
    }

    AgentCfg aeff = a;
    if (!effort_in.empty()) aeff.reasoning_effort = effort_in;
    if (!mode_in.empty()) aeff.mode = mode_in;
    if (!perm_in.empty()) aeff.permission_mode = perm_in;
    const std::string eff_mode = aeff.mode.empty() ? defaultModeFor(agent) : aeff.mode;
    std::string dsh_profile = "headless";
    if (agent == "deepseek") {
        for (size_t i = 0; i < a.args.size(); ++i) {
            if (a.args[i] == "--profile" && i + 1 < a.args.size()) dsh_profile = a.args[i + 1];
            else if (a.args[i].rfind("--profile=", 0) == 0) dsh_profile = a.args[i].substr(10);
        }
    }
    // deepseek 默认配置（headless）改走 sdk-preset JSON-RPC；显式配了其它 profile 保留旧路径。
    const bool dsh_sdk = (agent == "deepseek" && (dsh_profile == "headless" || dsh_profile == "sdk-preset"));

    long long tms = 0;
    bool ht = false;
    if (!optInt(p, "timeout_ms", tms, ht, err)) return false;
    long long timeout_ms = ht ? tms : (async_mode ? kAsyncDefaultTimeoutMs : (long long)a.timeout_ms);
    if (timeout_ms < 500) timeout_ms = 500;
    if (max_timeout_ms > 0 && timeout_ms > max_timeout_ms) timeout_ms = max_timeout_ms;

    std::map<std::string, std::string> env;
    std::string resolved;
    if (!resolveAgentCommand(agent, a, env, resolved)) {
        err = "找不到可执行的命令 " + clampUtf8(a.command, 120) + "（agent " + agent +
              "）：请先安装（install/update）或检查 command 与 env.PATH";
        return false;
    }

    // 会话续聊必须沿用会话记录的工作目录（各 CLI 的 session 校验录制 cwd），
    // 新会话落在插件数据目录的 workspace，避免随 agent 进程 cwd 漂移。
    std::string run_workdir = aeff.workdir;
    if (sess_agent) {
        if (!session_id.empty()) {
            json meta;
            std::string merr;
            if (!runSessionHelper(agent, "meta", session_id, aeff, meta, merr)) {
                err = "无法读取历史会话 " + session_id + "：" + merr;
                return false;
            }
            std::string cwd = meta.value("cwd", std::string());
            if (cwd.empty() || !dirExists(cwd)) {
                err = "历史会话记录的工作目录不存在：" +
                      clampUtf8(cwd.empty() ? std::string("(空)") : cwd, 200) +
                      "，无法继续该会话";
                return false;
            }
            run_workdir = cwd;
        } else if (run_workdir.empty()) {
            if (g_data_dir.empty()) {
                err = "插件数据目录未初始化";
                return false;
            }
            std::string ws = g_data_dir + "/agents/" + agent + "/workspace";
            if (!ensureDirs(ws)) {
                err = "无法创建 " + agent + " 工作目录";
                return false;
            }
            run_workdir = ws;
        }
    }

    std::vector<std::string> extra;
    AgentCfg arun = a;
    normalizeHarnessArgs(agent, arun, extra);
    std::string perr;
    std::string sdk_patch;
    if (!prepareAgentRun(agent, aeff, model, env, extra, perr, dsh_sdk ? &sdk_patch : nullptr)) {
        if (!sdk_patch.empty()) unlink(sdk_patch.c_str());
        err = perr.empty() ? "准备模型配置失败" : perr;
        return false;
    }
    std::vector<std::string> final_args;
    if (dsh_sdk) {
        // SDK JSON-RPC 模式：进程只负责握手/会话事件，提示词通过协议传递，不带 {prompt}/--json/--session-id。
        std::vector<std::string> sdk_args;
        for (size_t i = 0; i < arun.args.size(); ++i) {
            const std::string& s = arun.args[i];
            if (s == "{prompt}" || s == "{extra}") continue;
            if (s == "--profile") {
                if (i + 1 < arun.args.size()) ++i;
                continue;
            }
            if (s.rfind("--profile=", 0) == 0) continue;
            if (s == "--patch") {
                if (i + 1 < arun.args.size()) ++i;
                continue;
            }
            if (s == "--json" || s == "--session-id" || s == "--session") {
                if (s == "--session-id" && i + 1 < arun.args.size()) ++i;
                continue;
            }
            sdk_args.push_back(s);
        }
        sdk_args.push_back("--profile");
        sdk_args.push_back("sdk-preset");
        sdk_args.push_back("--patch");
        sdk_args.push_back(sdk_patch);
        final_args = sdk_args;
    } else {
        if (agent == "deepseek") {
            auto has_arg = [&](const std::string& flag) {
                return std::find(arun.args.begin(), arun.args.end(), flag) != arun.args.end();
            };
            if (!has_arg("--json")) extra.push_back("--json");
            if (!session_id.empty() && !has_arg("--session-id")) {
                extra.push_back("--session-id");
                extra.push_back(session_id);
            }
        } else if (agent == "codebuddy") {
            if (!session_id.empty()) {
                extra.push_back("--resume");
                extra.push_back(session_id);
            }
        } else if (agent == "kimi") {
            if (!session_id.empty()) {
                extra.push_back("--session");
                extra.push_back(session_id);
            }
        }
        final_args = buildArgs(arun, prompt, model, extra);
    }

    plan = RunPlan();
    plan.agent = agent;
    plan.model = model;
    plan.mode = eff_mode;
    plan.prompt = prompt;
    plan.session_id = session_id;
    plan.sess_agent = sess_agent;
    plan.dsh_sdk = dsh_sdk;
    plan.dsh_patch_path = sdk_patch;
    plan.run_workdir = run_workdir;
    plan.resolved = resolved;
    plan.env = env;
    plan.args = final_args;
    plan.aeff = aeff;
    plan.max_output_bytes = cfg.max_output_bytes;
    plan.timeout_ms = (int)timeout_ms;
    return true;
}

struct DshSdkRunResult {
    bool ok = false;
    bool cancelled = false;
    bool timed_out = false;
    int exit_code = -1;
    std::string error;
    std::string reply;
    std::string session_id;
};

// deepseek-harness 工作模式执行：dsh --profile sdk-preset + --patch(agent-preset-registry 默认预设)，
// 通过 SDK JSON-RPC(stdio) 驱动：initialize → (session/resume) → session/query → 事件流直到 idle → shutdown。
// 工作模式只决定 Agent 组合（工具/提示词/流程），权限由进程环境 DSH_PERMISSION_MODE 及 resume 的 permissionMode 独立控制。
DshSdkRunResult runDshSdk(const RunPlan& plan, RunCtrl* ctrl) {
    DshSdkRunResult res;
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    int in_fd = -1, out_fd = -1, err_fd = -1;
    pid_t pid = -1;
    int status = 0;
    bool reaped = false;

    auto hardStop = [&]() {
        if (in_fd >= 0) { close(in_fd); in_fd = -1; }
        if (out_fd >= 0) { close(out_fd); out_fd = -1; }
        if (err_fd >= 0) { close(err_fd); err_fd = -1; }
        if (pid > 0 && !reaped) {
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            int st = 0;
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
            }
            status = st;
            reaped = true;
        }
    };

    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        res.error = "创建 dsh 管道失败";
        if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        if (err_pipe[0] >= 0) { close(err_pipe[0]); close(err_pipe[1]); }
        return res;
    }

    std::map<std::string, std::string> envmap = effectiveEnv(plan.env);
    std::vector<std::string> envs;
    envs.reserve(envmap.size());
    for (const auto& kv : envmap) envs.push_back(kv.first + "=" + kv.second);
    std::vector<char*> envp;
    envp.reserve(envs.size() + 1);
    for (auto& s : envs) envp.push_back(const_cast<char*>(s.c_str()));
    envp.push_back(nullptr);

    std::vector<std::string> argv_s;
    argv_s.reserve(plan.args.size() + 1);
    argv_s.push_back(plan.resolved);
    for (const auto& a : plan.args) argv_s.push_back(a);
    std::vector<char*> argv;
    argv.reserve(argv_s.size() + 1);
    for (auto& s : argv_s) argv.push_back(const_cast<char*>(s.c_str()));
    argv.push_back(nullptr);

    pid = fork();
    if (pid < 0) {
        res.error = std::string("fork 失败: ") + strerror(errno);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        return res;
    }
    if (pid == 0) {
        setpgid(0, 0);
        if (!plan.run_workdir.empty() && chdir(plan.run_workdir.c_str()) != 0) _exit(126);
        if (dup2(in_pipe[0], STDIN_FILENO) < 0 || dup2(out_pipe[1], STDOUT_FILENO) < 0 ||
            dup2(err_pipe[1], STDERR_FILENO) < 0)
            _exit(126);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        execve(plan.resolved.c_str(), argv.data(), envp.data());
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[1]);
    in_fd = in_pipe[1];
    out_fd = out_pipe[0];
    err_fd = err_pipe[0];
    fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL) | O_NONBLOCK);
    fcntl(out_fd, F_SETFL, fcntl(out_fd, F_GETFL) | O_NONBLOCK);
    fcntl(err_fd, F_SETFL, fcntl(err_fd, F_GETFL) | O_NONBLOCK);

    const long long start_ms = nowMs();
    long long deadline = start_ms + (plan.timeout_ms > 0 ? plan.timeout_ms : 1000);
    std::deque<json> msgs;
    std::string linebuf, stderr_buf;
    bool out_eof = false, err_eof = false;

    auto readMore = [&](int wait_ms) {
        struct pollfd fds[2];
        int nf = 0, oi = -1, ei = -1;
        if (!out_eof && out_fd >= 0) {
            fds[nf].fd = out_fd;
            fds[nf].events = POLLIN | POLLHUP | POLLERR;
            fds[nf].revents = 0;
            oi = nf++;
        }
        if (!err_eof && err_fd >= 0) {
            fds[nf].fd = err_fd;
            fds[nf].events = POLLIN | POLLHUP | POLLERR;
            fds[nf].revents = 0;
            ei = nf++;
        }
        if (nf == 0) {
            usleep(20000);
            return;
        }
        int pr = poll(fds, nf, wait_ms);
        if (pr <= 0) return;
        char buf[8192];
        if (oi >= 0 && (fds[oi].revents & (POLLIN | POLLHUP | POLLERR))) {
            while (true) {
                ssize_t n = read(out_fd, buf, sizeof buf);
                if (n > 0) {
                    if (ctrl) ctrl->feed(buf, (size_t)n);
                    linebuf.append(buf, (size_t)n);
                    size_t pos;
                    while ((pos = linebuf.find('\n')) != std::string::npos) {
                        std::string line = trimCopy(linebuf.substr(0, pos));
                        linebuf.erase(0, pos + 1);
                        if (line.empty()) continue;
                        json j = json::parse(line, nullptr, false);
                        if (!j.is_discarded() && j.is_object()) msgs.push_back(j);
                    }
                } else if (n == 0) {
                    out_eof = true;
                    break;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else {
                    out_eof = true;
                    break;
                }
            }
        }
        if (ei >= 0 && (fds[ei].revents & (POLLIN | POLLHUP | POLLERR))) {
            while (true) {
                ssize_t n = read(err_fd, buf, sizeof buf);
                if (n > 0) {
                    if (ctrl) ctrl->feed(buf, (size_t)n);
                    stderr_buf.append(buf, (size_t)n);
                    if (stderr_buf.size() > 8192) stderr_buf.erase(0, stderr_buf.size() - 8192);
                } else if (n == 0) {
                    err_eof = true;
                    break;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else {
                    err_eof = true;
                    break;
                }
            }
        }
    };

    auto takeMsg = [&](json& out, std::string& e) -> bool {
        while (msgs.empty()) {
            if (ctrl && ctrl->cancel.load()) {
                res.cancelled = true;
                e = "任务已取消";
                return false;
            }
            long long now = nowMs();
            if (now >= deadline) {
                res.timed_out = true;
                e = "执行超时（" + std::to_string(plan.timeout_ms) + " ms）";
                return false;
            }
            int wait_ms = (int)std::min<long long>(deadline - now, 100);
            readMore(wait_ms);
            if (msgs.empty() && out_eof) {
                readMore(0);
                if (msgs.empty()) {
                    std::string tail = clampUtf8(trimCopy(stderr_buf), 500);
                    e = tail.empty() ? "dsh 进程提前退出" : "dsh 进程提前退出：" + tail;
                    return false;
                }
            }
        }
        out = msgs.front();
        msgs.pop_front();
        return true;
    };

    auto writeText = [&](const std::string& s, std::string& e) -> bool {
        size_t off = 0;
        while (off < s.size()) {
            if (ctrl && ctrl->cancel.load()) {
                res.cancelled = true;
                e = "任务已取消";
                return false;
            }
            if (nowMs() >= deadline) {
                res.timed_out = true;
                e = "执行超时（" + std::to_string(plan.timeout_ms) + " ms）";
                return false;
            }
            ssize_t n = write(in_fd, s.data() + off, s.size() - off);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                struct pollfd pf;
                pf.fd = in_fd;
                pf.events = POLLOUT;
                pf.revents = 0;
                poll(&pf, 1, 100);
                continue;
            }
            e = std::string("写入 dsh 失败: ") + strerror(errno);
            return false;
        }
        return true;
    };

    auto sendReq = [&](long long id, const char* method, const json& params, std::string& e) -> bool {
        json req;
        req["jsonrpc"] = "2.0";
        req["id"] = id;
        req["method"] = method;
        if (!params.is_null()) req["params"] = params;
        return writeText(req.dump() + "\n", e);
    };

    auto waitResp = [&](long long id, json& resp, std::string& e) -> bool {
        std::vector<json> def;
        while (true) {
            json m;
            if (!takeMsg(m, e)) return false;
            if (m.contains("id") && m["id"].is_number() && (long long)m["id"].get<double>() == id) {
                resp = m;
                for (auto it = def.rbegin(); it != def.rend(); ++it) msgs.push_front(*it);
                return true;
            }
            def.push_back(m);
        }
    };

    auto rpcError = [](const json& resp) -> std::string {
        if (!resp.is_object() || !resp.contains("error")) return std::string();
        const json& er = resp["error"];
        if (er.is_string()) return er.get<std::string>();
        if (er.is_object()) {
            std::string m = er.contains("message") && er["message"].is_string()
                                ? er["message"].get<std::string>() : std::string();
            if (m.empty()) return er.dump();
            return m;
        }
        return er.dump();
    };

    auto failFast = [&]() -> DshSdkRunResult {
        hardStop();
        return res;
    };

    std::string e;
    json resp;

    // 1) initialize：进程级 SDK 握手（cwd 为本次会话工作目录）。
    json init_params;
    init_params["cwd"] = plan.run_workdir.empty() ? std::string("/") : plan.run_workdir;
    init_params["provider"] = "deepseek-official";
    init_params["model"] = plan.model.empty() ? std::string("deepseek-flash") : plan.model;
    if (!sendReq(1, "initialize", init_params, e) || !waitResp(1, resp, e)) {
        if (!res.cancelled && !res.timed_out) res.error = e;
        return failFast();
    }
    if (!rpcError(resp).empty()) {
        res.error = "dsh initialize 失败：" + rpcError(resp);
        return failFast();
    }

    // 2) 新会话由客户端生成 session id；续聊先 session/resume 恢复已有日志。
    std::string sid = plan.session_id;
    const bool resumed = !sid.empty();
    if (resumed) {
        json rp;
        rp["sessionId"] = sid;
        if (!plan.aeff.permission_mode.empty()) rp["permissionMode"] = plan.aeff.permission_mode;
        if (!sendReq(2, "session/resume", rp, e) || !waitResp(2, resp, e)) {
            if (!res.cancelled && !res.timed_out) res.error = e;
            return failFast();
        }
        if (!rpcError(resp).empty()) {
            res.error = "dsh 恢复会话失败：" + rpcError(resp);
            return failFast();
        }
    } else {
        std::random_device rd;
        char hex[33];
        for (int i = 0; i < 16; ++i) snprintf(hex + i * 2, 3, "%02x", (unsigned)(rd() & 0xff));
        hex[32] = '\0';
        sid = std::string("session-") + hex;
    }

    // 3) session/query 提交提示词（返回 messageId 后事件异步流式推送）。
    json qp;
    qp["sessionId"] = sid;
    json blocks = json::array();
    json text_block;
    text_block["type"] = "text";
    text_block["text"] = plan.prompt;
    blocks.push_back(text_block);
    qp["contentBlocks"] = blocks;
    if (!sendReq(3, "session/query", qp, e) || !waitResp(3, resp, e)) {
        if (!res.cancelled && !res.timed_out) res.error = e;
        return failFast();
    }
    if (!rpcError(resp).empty()) {
        res.error = "dsh 提交提示词失败：" + rpcError(resp);
        return failFast();
    }
    std::string command_id;
    if (resp.contains("result") && resp["result"].is_object() &&
        resp["result"].value("kind", std::string()) == "command") {
        command_id = resp["result"].contains("execution") ? resp["result"]["execution"].dump() : "1";
    }

    // 4) 折叠 session.event：取最终 assistant/message 文本；turn/end 判定完成或失败；session.status idle 结束。
    std::string last_text, all_text, turn_kind, turn_error, query_completed_text;
    bool command_done = false;
    bool idle = false;
    while (true) {
        json m;
        if (!takeMsg(m, e)) {
            if (!res.cancelled && !res.timed_out) res.error = e;
            return failFast();
        }
        std::string method = m.value("method", std::string());
        if (method == "session.status") {
            if (m.contains("params") && m["params"].is_object()) {
                const json& pr = m["params"];
                if (pr.value("sessionId", std::string()) == sid &&
                    pr.value("status", std::string()) == "idle") {
                    idle = true;
                    break;
                }
            }
        } else if (method == "session.query.completed") {
            if (m.contains("params") && m["params"].is_object()) {
                const json& pr = m["params"];
                if (pr.value("sessionId", std::string()) == sid) {
                    command_done = true;
                    query_completed_text = pr.value("finalResponse", std::string());
                    if (!command_id.empty()) break;
                }
            }
        } else if (method == "session.event") {
            if (!m.contains("params") || !m["params"].is_object()) continue;
            const json& pr = m["params"];
            if (pr.value("sessionId", std::string()) != sid) continue;
            if (!pr.contains("event") || !pr["event"].is_object()) continue;
            const json& ev = pr["event"];
            std::string et = ev.value("type", std::string());
            const json* data = (ev.contains("data") && ev["data"].is_object()) ? &ev["data"] : nullptr;
            if (et == "assistant/message" && data) {
                std::string txt;
                if (data->contains("message") && (*data)["message"].is_object()) {
                    const json& msg = (*data)["message"];
                    if (msg.contains("content")) {
                        const json& c = msg["content"];
                        if (c.is_string()) {
                            txt = c.get<std::string>();
                        } else if (c.is_array()) {
                            for (const auto& b : c) {
                                if (b.is_object() && b.value("type", std::string()) == "text" &&
                                    b.contains("text") && b["text"].is_string())
                                    txt += b["text"].get<std::string>();
                            }
                        }
                    }
                }
                if (!txt.empty()) {
                    last_text = txt;
                    if (!all_text.empty()) all_text += "\n";
                    all_text += txt;
                }
            } else if (et == "turn/end" && data) {
                if (data->contains("reason") && (*data)["reason"].is_object()) {
                    const json& reason = (*data)["reason"];
                    turn_kind = reason.value("kind", std::string());
                    if (reason.contains("error")) {
                        const json& er = reason["error"];
                        if (er.is_string()) turn_error = er.get<std::string>();
                        else if (er.is_object()) {
                            turn_error = er.contains("message") && er["message"].is_string()
                                             ? er["message"].get<std::string>() : std::string();
                            if (turn_error.empty()) turn_error = er.dump();
                        }
                    }
                }
            }
        }
    }
    (void)idle;

    std::string reply;
    if (!command_id.empty() && !query_completed_text.empty()) reply = query_completed_text;
    else reply = !last_text.empty() ? last_text : all_text;
    if (turn_kind == "error") {
        res.error = turn_error.empty() ? "dsh 执行失败（error）" : turn_error;
        return failFast();
    }
    if (turn_kind == "blocked") {
        res.error = "dsh 执行被阻止（blocked）";
        return failFast();
    }
    if (turn_kind == "aborted") {
        res.error = turn_error.empty() ? "dsh 执行被中止（aborted）" : turn_error;
        return failFast();
    }
    if (turn_kind == "interrupted" || turn_kind == "forked") {
        res.error = "dsh 执行未正常完成（" + turn_kind + "）";
        return failFast();
    }
    if (trimCopy(reply).empty()) {
        res.error = turn_kind == "max-tokens" ? "dsh 达到 token 上限且没有返回内容"
                                               : (command_done ? "CLI 没有返回内容" : "dsh 没有返回内容");
        return failFast();
    }
    reply = trimCopy(reply);
    res.ok = true;
    res.reply = reply;
    res.session_id = sid;

    // 5) shutdown 并回收进程；收尾阶段的异常不覆盖已拿到的回复。
    std::string se;
    json sresp;
    long long keep_deadline = deadline;
    deadline = std::min(deadline, nowMs() + 3000);
    bool shut_sent = sendReq(4, "shutdown", json(), se);
    if (shut_sent) waitResp(4, sresp, se);
    deadline = keep_deadline;
    if (in_fd >= 0) { close(in_fd); in_fd = -1; }
    if (out_fd >= 0) { close(out_fd); out_fd = -1; }
    if (err_fd >= 0) { close(err_fd); err_fd = -1; }
    if (!reaped && pid > 0) {
        long long end = nowMs() + 1500;
        while (nowMs() < end) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || w < 0) {
                reaped = true;
                break;
            }
            usleep(20000);
        }
        if (!reaped) {
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            int st = 0;
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
            }
            status = st;
            reaped = true;
        }
    }
    if (reaped) {
        if (WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) res.exit_code = 128 + WTERMSIG(status);
    }
    return res;
}

struct RunOutcome {
    bool ok = false;
    bool cancelled = false;
    bool timed_out = false;
    std::string error;
    json data = json::object();
};

RunOutcome executeRunPlan(const RunPlan& plan, RunCtrl* ctrl) {
    RunOutcome res;
    std::string out, errout, rerr;
    int code = -1;
    bool tout = false, trunc_out = false;
    long long t0 = nowMs();
    bool ok = false;
    std::string reply, parsed_sid, out_err;
    bool parsed = false;
    if (plan.dsh_sdk) {
        DshSdkRunResult r = runDshSdk(plan, ctrl);
        if (!plan.dsh_patch_path.empty()) unlink(plan.dsh_patch_path.c_str());
        if (!r.ok) {
            res.cancelled = r.cancelled;
            res.timed_out = r.timed_out;
            res.error = r.error.empty() ? "dsh 执行失败" : r.error;
            return res;
        }
        ok = true;
        code = r.exit_code;
        out = r.reply;
        reply = r.reply;
        parsed_sid = r.session_id;
        parsed = true;
    } else {
        ok = runProcess(plan.resolved, plan.args, plan.env, plan.run_workdir, plan.timeout_ms,
                        out, errout, code, tout, trunc_out, rerr, ctrl);
        if (plan.agent == "deepseek") parsed = parseDshJsonOutput(out, reply, parsed_sid);
        else if (plan.agent == "codebuddy") parsed = parseCodebuddyJsonOutput(out, reply, parsed_sid, out_err);
        else if (plan.agent == "kimi") parsed = parseKimiJsonOutput(out, reply, parsed_sid, out_err);
    }
    long long elapsed = nowMs() - t0;
    if (!ok) {
        if (ctrl && ctrl->cancelled.load()) {
            res.cancelled = true;
            res.error = "任务已取消";
            return res;
        }
        res.timed_out = tout;
        if (plan.agent == "deepseek") {
            std::string derr = dshErrorFromOutput(out);
            if (!derr.empty()) {
                res.error = derr;
                return res;
            }
        } else if (!out_err.empty()) {
            res.error = out_err;
            return res;
        }
        res.error = rerr.empty() ? "CLI 执行失败" : rerr;
        return res;
    }
    if (!parsed) reply = extractCliText(out);
    if (!out_err.empty() && trimCopy(reply).empty()) {
        res.error = out_err;
        return res;
    }
    reply = trimCopy(reply);
    if (reply.empty()) {
        std::string tail = clampUtf8(trimCopy(errout.empty() ? out : errout), 300);
        res.error = tail.empty() ? "CLI 没有返回内容" : "CLI 没有返回内容：" + tail;
        return res;
    }
    bool truncated = trunc_out;
    size_t maxb = plan.max_output_bytes;
    if (maxb < 512) maxb = 512;
    if (maxb > kMaxOutputBytes) maxb = kMaxOutputBytes;
    if (reply.size() > maxb) {
        reply = clampUtf8(reply, maxb);
        truncated = true;
    }
    sanitizeUtf8(reply);

    std::string out_sid = !plan.session_id.empty() ? plan.session_id : parsed_sid;
    json sess_meta;
    if (plan.sess_agent && !out_sid.empty()) {
        json m;
        std::string me;
        if (runSessionHelper(plan.agent, "meta", out_sid, plan.aeff, m, me)) sess_meta = m;
    }

    json data;
    data["agent"] = plan.agent;
    data["command"] = plan.resolved;
    data["model"] = plan.model;
    data["mode"] = plan.mode;
    data["permission_mode"] = plan.aeff.permission_mode;
    data["reasoning_effort"] = plan.aeff.reasoning_effort;
    data["reply"] = reply;
    data["text"] = reply;
    data["elapsed_ms"] = elapsed;
    data["exit_code"] = code;
    data["output_bytes"] = (long long)out.size();
    data["truncated"] = truncated;
    if (plan.sess_agent) {
        data["session_id"] = out_sid;
        data["session_cwd"] = plan.run_workdir;
        if (sess_meta.is_object() && !sess_meta.empty()) {
            if (sess_meta.contains("title") && sess_meta["title"].is_string())
                data["session_title"] = sess_meta["title"];
            if (sess_meta.contains("cwd") && sess_meta["cwd"].is_string() &&
                !sess_meta["cwd"].get<std::string>().empty())
                data["session_cwd"] = sess_meta["cwd"];
            if (sess_meta.contains("updated_at")) data["session_updated_at"] = sess_meta["updated_at"];
            if (sess_meta.contains("turns")) data["session_turns"] = sess_meta["turns"];
        }
    }
    while (data.dump().size() > kMaxResultJsonBytes && reply.size() > 256) {
        size_t next = reply.size() * 3 / 4;
        if (next >= reply.size()) next = reply.size() - 1;
        reply = clampUtf8(reply, next);
        data["reply"] = reply;
        data["text"] = reply;
        data["truncated"] = true;
    }
    res.ok = true;
    res.data = data;
    return res;
}

json doRun(const json& p) {
    RunPlan plan;
    std::string err;
    if (!buildRunPlan(p, kMaxTimeoutMs, false, plan, err)) return failJson(err);
    RunOutcome r = executeRunPlan(plan, nullptr);
    if (!r.ok) return failJson(r.error);
    return okJson(r.data);
}

// ---- 异步长任务（job_start / job_get / job_list / job_cancel） ----
struct AsyncJob {
    std::string id;
    std::string request_id;
    std::string agent;
    std::string model;
    std::string mode;
    std::string permission_mode;
    long long started_ms = 0;
    long long updated_ms = 0;
    long long finished_ms = 0;
    long long timeout_ms = 0;
    std::string state = "running";   // running/succeeded/failed/cancelled/timeout
    std::string phase = "starting";  // starting/running/finalizing/done
    std::string error;
    json result = json::object();
    std::shared_ptr<RunCtrl> ctrl;
    std::thread th;
    bool done = false;
    bool cancel_requested = false;
    std::mutex mu;
};

std::mutex g_jobs_mu;
std::map<std::string, std::shared_ptr<AsyncJob>> g_jobs;
std::atomic<long long> g_job_seq{0};

std::string progressSnippet(const std::string& raw) {
    std::string s = stripAnsi(raw);
    s = trimCopy(s);
    sanitizeUtf8(s);
    if (s.size() > 1200) s = clampUtf8(s.substr(s.size() - 1200), 1200);
    return s;
}

json jobSnapshot(const std::shared_ptr<AsyncJob>& j, bool full) {
    long long now = nowMs();
    std::lock_guard<std::mutex> lk(j->mu);
    json d = json::object();
    d["id"] = j->id;
    d["job_id"] = j->id;
    d["request_id"] = j->request_id;
    d["agent"] = j->agent;
    d["model"] = j->model;
    d["mode"] = j->mode;
    d["permission_mode"] = j->permission_mode;
    d["state"] = j->state;
    d["phase"] = j->phase;
    d["started_ms"] = j->started_ms;
    d["updated_ms"] = j->done ? j->updated_ms : now;
    d["finished_ms"] = j->finished_ms;
    d["timeout_ms"] = j->timeout_ms;
    d["elapsed_ms"] = j->finished_ms > 0 ? (j->finished_ms - j->started_ms)
                                        : (j->started_ms > 0 ? now - j->started_ms : 0);
    d["cancel_requested"] = j->cancel_requested;
    if (j->ctrl) {
        d["output_bytes"] = j->ctrl->bytes.load();
        d["last_output_ms"] = j->ctrl->last_output_ms.load();
        d["progress"] = progressSnippet(j->ctrl->tailText());
    } else {
        d["output_bytes"] = 0;
    }
    if (j->state == "succeeded") {
        if (full && j->result.is_object()) {
            for (auto it = j->result.begin(); it != j->result.end(); ++it) d[it.key()] = it.value();
        }
        d["id"] = j->id;
        d["job_id"] = j->id;
        d["state"] = j->state;
    } else if (!j->done) {
        d["error"] = "";
    } else {
        d["error"] = j->error;
    }
    return d;
}

std::string jobIdParam(const json& p) {
    if (!p.is_object()) return std::string();
    auto pick = [&](const char* k) -> std::string {
        auto it = p.find(k);
        if (it != p.end() && it->is_string()) return trimCopy(it->get<std::string>());
        return std::string();
    };
    std::string id = pick("id");
    if (id.empty()) id = pick("job_id");
    return id;
}

std::shared_ptr<AsyncJob> findJob(const std::string& id) {
    std::lock_guard<std::mutex> lk(g_jobs_mu);
    auto it = g_jobs.find(id);
    return it == g_jobs.end() ? nullptr : it->second;
}

std::shared_ptr<AsyncJob> findByRequestId(const std::string& rid) {
    if (rid.empty()) return nullptr;
    std::lock_guard<std::mutex> lk(g_jobs_mu);
    for (const auto& kv : g_jobs) {
        if (kv.second && kv.second->request_id == rid) return kv.second;
    }
    return nullptr;
}

void pruneJobsLocked(std::vector<std::shared_ptr<AsyncJob>>& to_join) {
    size_t total = g_jobs.size();
    if (total <= kMaxKeptJobs) return;
    // 先按完成时间收集终态任务，超过保留上限的淘汰；运行中的任务不能淘汰
    std::vector<std::pair<long long, std::string>> done;
    for (const auto& kv : g_jobs) {
        if (!kv.second) continue;
        std::lock_guard<std::mutex> jl(kv.second->mu);
        if (kv.second->done) done.push_back({kv.second->finished_ms, kv.first});
    }
    std::sort(done.begin(), done.end());
    size_t need = total > kMaxKeptJobs ? total - kMaxKeptJobs : 0;
    for (size_t i = 0; i < done.size() && i < need; ++i) {
        auto it = g_jobs.find(done[i].second);
        if (it == g_jobs.end()) continue;
        to_join.push_back(it->second);
        g_jobs.erase(it);
    }
}

json doJobStart(const json& p) {
    std::string request_id;
    if (p.is_object() && p.contains("request_id")) {
        if (!p["request_id"].is_string()) return failJson("request_id 必须是字符串");
        request_id = trimCopy(p["request_id"].get<std::string>());
        if (request_id.size() > 128) return failJson("request_id 过长（最大 128）");
    }
    if (!request_id.empty()) {
        auto ex = findByRequestId(request_id);
        if (ex) return okJson(jobSnapshot(ex, false));
    }
    RunPlan plan;
    std::string perr;
    if (!buildRunPlan(p, kAsyncMaxTimeoutMs, true, plan, perr)) return failJson(perr);

    std::shared_ptr<AsyncJob> job = std::make_shared<AsyncJob>();
    std::vector<std::shared_ptr<AsyncJob>> to_join;
    {
        std::lock_guard<std::mutex> lk(g_jobs_mu);
        if (!request_id.empty()) {
            for (const auto& kv : g_jobs) {
                if (kv.second && kv.second->request_id == request_id)
                    return okJson(jobSnapshot(kv.second, false));
            }
        }
        size_t active = 0;
        for (const auto& kv : g_jobs) {
            if (!kv.second) continue;
            std::lock_guard<std::mutex> jl(kv.second->mu);
            if (!kv.second->done) ++active;
        }
        if (active >= kMaxActiveJobs)
            return failJson("同时进行的编程任务已达上限（4），请稍后再试");
        long long now = nowMs();
        long long seq = ++g_job_seq;
        job->id = "cg-" + std::to_string((long long)getpid()) + "-" + std::to_string(now) + "-" +
                  std::to_string(seq);
        job->request_id = request_id;
        job->agent = plan.agent;
        job->model = plan.model;
        job->mode = plan.mode;
        job->permission_mode = plan.aeff.permission_mode;
        job->started_ms = now;
        job->updated_ms = now;
        job->timeout_ms = plan.timeout_ms;
        job->ctrl = std::make_shared<RunCtrl>();
        g_jobs[job->id] = job;
        pruneJobsLocked(to_join);
    }
    for (auto& j : to_join) {
        if (j && j->th.joinable()) j->th.join();
    }
    try {
        job->th = std::thread([job, plan]() mutable {
            {
                std::lock_guard<std::mutex> lk(job->mu);
                job->phase = "running";
                job->updated_ms = nowMs();
            }
            RunOutcome r = executeRunPlan(plan, job->ctrl.get());
            std::lock_guard<std::mutex> lk(job->mu);
            job->finished_ms = nowMs();
            job->updated_ms = job->finished_ms;
            job->done = true;
            job->phase = "done";
            if (r.ok) {
                job->state = "succeeded";
                job->result = r.data;
            } else if (job->cancel_requested || (job->ctrl && job->ctrl->cancelled.load())) {
                job->state = "cancelled";
                job->error = "任务已取消";
            } else if (r.timed_out) {
                job->state = "timeout";
                job->error = r.error.empty() ? "执行超时" : r.error;
            } else {
                job->state = "failed";
                job->error = r.error.empty() ? "CLI 执行失败" : r.error;
            }
        });
    } catch (const std::exception& e) {
        std::lock_guard<std::mutex> lk(job->mu);
        job->state = "failed";
        job->phase = "done";
        job->done = true;
        job->finished_ms = job->updated_ms = nowMs();
        job->error = std::string("启动任务线程失败: ") + e.what();
        return failJson(job->error);
    }
    return okJson(jobSnapshot(job, false));
}

json doJobGet(const json& p) {
    std::string id = jobIdParam(p);
    if (id.empty()) return failJson("缺少任务 id");
    auto job = findJob(id);
    if (!job) return failJson("任务不存在或已过期");
    return okJson(jobSnapshot(job, true));
}

json doJobList(const json& p) {
    bool active_only = false;
    if (p.is_object() && p.contains("active_only")) {
        if (p["active_only"].is_boolean()) active_only = p["active_only"].get<bool>();
        else if (p["active_only"].is_number()) active_only = p["active_only"].get<double>() != 0;
    }
    std::vector<std::shared_ptr<AsyncJob>> list;
    {
        std::lock_guard<std::mutex> lk(g_jobs_mu);
        for (const auto& kv : g_jobs)
            if (kv.second) list.push_back(kv.second);
    }
    int active_n = 0;
    std::vector<std::pair<bool, json>> tmp;
    for (auto& j : list) {
        bool active = false;
        {
            std::lock_guard<std::mutex> lk(j->mu);
            active = !j->done;
            if (active) ++active_n;
        }
        if (active_only && !active) continue;
        tmp.push_back({active, jobSnapshot(j, false)});
    }
    std::sort(tmp.begin(), tmp.end(), [](const std::pair<bool, json>& a, const std::pair<bool, json>& b) {
        if (a.first != b.first) return a.first > b.first;
        return a.second.value("started_ms", 0LL) > b.second.value("started_ms", 0LL);
    });
    json arr = json::array();
    for (auto& it : tmp) {
        if (arr.size() >= kMaxKeptJobs) break;
        arr.push_back(it.second);
    }
    return okJson(json{{"items", arr}, {"total", (int)arr.size()}, {"active", active_n}});
}

json doJobCancel(const json& p) {
    std::string id = jobIdParam(p);
    std::string request_id = p.is_object() && p.contains("request_id") && p["request_id"].is_string()
                                 ? p["request_id"].get<std::string>() : std::string();
    if (id.empty() && request_id.empty()) return failJson("缺少任务 id 或 request_id");
    auto job = id.empty() ? findByRequestId(request_id) : findJob(id);
    if (!job) return failJson("任务不存在或已过期");
    {
        std::lock_guard<std::mutex> lk(job->mu);
        if (!job->done) {
            job->cancel_requested = true;
            job->phase = "cancelling";
            job->updated_ms = nowMs();
            if (job->ctrl) job->ctrl->cancel.store(true);
        }
    }
    return okJson(jobSnapshot(job, false));
}

int pluginBusy() {
    std::vector<std::shared_ptr<AsyncJob>> list;
    {
        std::lock_guard<std::mutex> lk(g_jobs_mu);
        for (const auto& kv : g_jobs)
            if (kv.second) list.push_back(kv.second);
    }
    for (auto& j : list) {
        std::lock_guard<std::mutex> lk(j->mu);
        if (!j->done) return 1;
    }
    return 0;
}

void pluginShutdown() {
    std::vector<std::shared_ptr<AsyncJob>> list;
    {
        std::lock_guard<std::mutex> lk(g_jobs_mu);
        for (const auto& kv : g_jobs)
            if (kv.second) list.push_back(kv.second);
    }
    for (auto& j : list) {
        std::lock_guard<std::mutex> lk(j->mu);
        if (!j->done) {
            j->cancel_requested = true;
            if (j->ctrl) j->ctrl->cancel.store(true);
        }
    }
    for (auto& j : list) {
        if (j && j->th.joinable()) j->th.join();
    }
}

const char* uiJson() {
    static const std::string s = buildUiJson();
    return s.c_str();
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    static const rt_plugin_desc kDesc = {
        RT_PLUGIN_ABI,
        rt_plugin_meta_coding_agent::id,
        rt_plugin_meta_coding_agent::name,
        rt_plugin_meta_coding_agent::version,
        rt_plugin_meta_coding_agent::description,
        uiJson(),
        kOps,
        rt_plugin_meta_coding_agent::arch,
        nullptr,
        rt_plugin_meta_coding_agent::default_enabled,
        __DATE__,
        rt_plugin_meta_coding_agent::kind,
        rt_plugin_meta_coding_agent::host_min,
    };
    return &kDesc;
}

extern "C" __attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_data_dir = (host && host->data_dir) ? host->data_dir() : "";
    return 0;
}

static json runPlugin(const std::string& name, const json& p) {
    if (name == "about") return doAbout();
    if (name == "probe") return doProbe(p);
    if (name == "runtime") return doRuntime();
    if (name == "agent_status") return doAgentStatus(p);
    if (name == "config_get") return doConfigGet(p);
    if (name == "config_set") return doConfigSet(p);
    if (name == "install") return doInstall(p, false);
    if (name == "update") return doInstall(p, true);
    if (name == "sessions") return doSessions(p);
    if (name == "session_get") return doSessionGet(p);
    if (name == "run") return doRun(p);
    if (name == "job_start") return doJobStart(p);
    if (name == "job_get") return doJobGet(p);
    if (name == "job_list") return doJobList(p);
    if (name == "job_cancel") return doJobCancel(p);
    return failJson("不支持的操作: " + name);
}

RT_PLUGIN_INVOKE(runPlugin, "编程 Agent 插件执行失败")

extern "C" __attribute__((visibility("default"))) int rt_plugin_busy(void) {
    return pluginBusy();
}

extern "C" __attribute__((visibility("default"))) void rt_plugin_shutdown(void) {
    pluginShutdown();
}

extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

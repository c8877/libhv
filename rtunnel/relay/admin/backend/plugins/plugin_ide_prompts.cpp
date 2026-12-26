// 插件 IDE 提示词库：内置种子、active 选择与模板渲染。
#include "plugins/plugin_ide_prompts.hpp"

#include "core/admin_db.hpp"

using nlohmann::json;

namespace pluginideprompt {

// 由 api_plugin_ide.cpp 提供（与 generate 的系统提示词保持同一份规则）。
std::string ideDefaultGeneratePrompt();

namespace {

const char* kDevelopPrompt = R"PROMPT(你是 rtunnel 插件 IDE 的源码实现助手。user 消息是一个 JSON，包含 current_spec（含 plugin/requirements/ops/ui/source 骨架）、taxonomy、hosts、limits 与 intent。
任务：把 current_spec.source 里的骨架实现成完整、可编译、可运行的插件源码。
只输出一个 JSON 对象，不要 markdown 代码围栏，不要解释：{"summary":"中文摘要<=80字","notes":["...最多3条"],"spec":{"source":"完整 C++ 源码"}}。
规则：
1. spec.source 必须是完整、可直接编译的 C++ 源码（<=240KB），保留 current_spec.source 中已有的 kOps、kUi、常量、helper 与全部导出符号；把每个 TODO / 未实现 / 占位返回替换为真实实现逻辑，不得保留 TODO 或“未实现”字样。
2. 只使用标准 C/C++ 头文件与骨架已包含的头文件（rt_plugin.h、plugin_meta_generated.h、rt_plugin_json.hpp、cpputil/json.hpp）；不要 include 仓库内部其他头文件；需要特权时使用骨架已有的 g_host/rootCall/strParam/intParam/dataPath 等；不要调用不存在的宿主 API。
3. 保持 kOps 与 current_spec.ops 一致、kUi 与 current_spec.ui 一致，op 名称、参数、返回字段与界面卡片绑定不能改动。成功返回 {ok:true,data:{...}}，业务返回字段必须位于 data 内；失败返回 {ok:false,error:"..."}，并校验输入。
4. 同一插件源码内不要依赖外部文件、线程或未声明函数；资源释放、缓冲区与字符串长度要做边界检查；输出 JSON 中的源码必须正确转义换行与引号。
5. 若某个 op 需要真实业务逻辑而信息不足，按 requirements/ops 描述给出合理且可运行的实现，并在 notes 写明假设。
6. 只输出一个 JSON 对象，不要调用工具、不要输出思考过程或 markdown。
)PROMPT";

const char* kDebugPrompt = R"PROMPT(你是 rtunnel 插件 IDE 的调试修复助手。user 消息是 JSON，包含 current_spec（含 source）、错误信息（error 或 payload.error）、taxonomy/hosts/limits 与 intent。
任务：根据错误信息修复 current_spec.source，使它通过静态验证并成功编译/运行，同时保持原有功能与界面协议不变。
只输出一个 JSON 对象，不要 markdown 围栏，不要解释：{"summary":"中文摘要<=80字","notes":["..."],"spec":{"source":"修复后的完整 C++ 源码"}}。
规则：
1. 逐条分析错误（未声明标识符、命名空间/大括号不匹配、类型不匹配、缺头文件、语法错误等），给出完整修复后的 source（<=240KB）。
2. 保留 kOps、kUi、op 名称、参数/返回结构与导出符号（rt_plugin_entry / RT_PLUGIN_INVOKE / rt_plugin_free）；不要通过删除功能或把 TODO/未实现塞回去来绕过错误。
3. 只使用标准头文件与骨架已包含的头文件；不要引入仓库内部额外头文件；特权操作用骨架已有的 g_host/rootCall 等封装。
4. 修复后在整个文件范围内检查括号/分号/字符串转义，确保 source 自洽可编译；在 notes 简述根因与修复点。
5. 只输出一个 JSON 对象，不要输出 markdown 或多余解释。
)PROMPT";

const char* kVerifyPrompt = R"PROMPT(你是 rtunnel 插件 IDE 的代码审查助手。user 消息是 JSON，包含 current_spec（spec 与 source）、taxonomy/hosts/limits。
任务：审查实现的完整性、正确性、安全性与界面一致性，只报告问题，不修改源码。
只输出一个 JSON 对象，不要 markdown 围栏，不要解释：{"summary":"中文摘要<=80字","notes":["..."],"issues":[{"severity":"error|warning","message":"具体问题"}]}。
规则：
1. 检查 spec.source 是否包含导出符号、是否仍残留 TODO/未实现/占位返回、op 与 kOps/kUi 是否一致。
2. 检查危险参数是否校验（命令/路径/unit/长度/枚举）、root 特权是否走已有封装、是否有未转义输入或越界风险。
3. 检查界面卡片绑定的 op 是否存在、字段/列与返回字段是否对应、是否缺少 confirm 等必要提示。
4. issues 按严重程度排序；没有问题时返回空数组。不要输出修改后的源码。
)PROMPT";

const char* kIteratePrompt = R"PROMPT(你是 rtunnel 插件 IDE 的提示词优化专家。user 消息是 JSON，包含 stage、current_prompt、stats（使用次数/成功/失败）、recent_runs（近期错误或备注摘要）与可选 guidance。
任务：针对当前提示词的失败原因与可改进点，提炼一版更清晰、更稳定、更可执行的提示词。
只输出一个 JSON 对象，不要 markdown 围栏，不要解释：{"summary":"中文摘要<=80字","content":"改进后的完整提示词文本"}。
规则：
1. 保留阶段输出契约（必须返回的 JSON 字段、spec.source 的约束、保留导出符号与 kOps/kUi 等），不要把具体项目名或一次性错误写死成硬编码规则。
2. 根据 recent_runs 的失败模式补充明确约束（例如格式、截断、转义、工具调用、缺失字段、实现边界）。
3. 提示词用中文、分点、可直接作为 system prompt 使用，内容<=32KB；不要包含 markdown 代码围栏。
4. content 必须是非空字符串；summary 说明本版改动要点。
)PROMPT";

} // namespace

std::vector<std::string> stages() {
    return {"generate", "develop", "debug", "compile_fix", "verify", "iterate"};
}

const char* revisionRules() {
    return R"PROMPT(
本次是续开发，以下规则优先于上文针对骨架的约束：
- 以 current_spec.source 为现有实现，按本次 intent 实际修改代码，保留未要求改动的功能。
- 局部修改优先只返回 {"summary":"…","spec":{"source_edits":[{"old":"原始片段","new":"新片段"}]}}。old 必须从 current_spec.source 逐字复制且只出现一次；在原文件中各处互不重叠，不用行号或统一 diff；new 可为空以删除。可用一小段有唯一上下文的 old 在其前后插入代码。
- 不要同时返回 source 和 source_edits。只有大范围重写才返回完整 spec.source；无论哪种方式均须保留全部 ABI 导出符号。
- 如需变更操作、界面、需求、能力或验收用例，在 spec 同时返回相关完整字段；否则保留已有契约。
- 源码中的 kOps/kUi 必须与 spec.ops/ui 一致。不得改动 kind 和 plugin 元数据。
)PROMPT";
}

const char* stageDescription(const std::string& stage) {
    if (stage == "generate") return "自然语言生成完整插件 spec";
    if (stage == "develop") return "根据骨架实现完整插件源码";
    if (stage == "debug") return "根据验证/运行错误修复源码";
    if (stage == "compile_fix") return "根据编译错误修复源码";
    if (stage == "verify") return "审查 spec 与源码质量";
    if (stage == "iterate") return "根据运行统计提炼新提示词";
    return "";
}

std::string builtinPrompt(const std::string& stage) {
    if (stage == "generate") return ideDefaultGeneratePrompt();
    if (stage == "develop") return kDevelopPrompt;
    if (stage == "debug") return kDebugPrompt;
    if (stage == "compile_fix") return kDebugPrompt;
    if (stage == "verify") return kVerifyPrompt;
    if (stage == "iterate") return kIteratePrompt;
    return ideDefaultGeneratePrompt();
}

void seedIfEmpty(AdminDb& db, const std::string& actor) {
    for (const auto& stage : stages()) {
        std::string out;
        int total = 0;
        if (db.pluginIdePromptList(stage, "", 1, 1, out)) {
            json j = json::parse(out, nullptr, false);
            if (j.is_object()) total = (int)j.value("total", 0LL);
        }
        if (total > 0) continue;
        long long id = 0;
        std::string err;
        std::string vars = "{\"intent\":\"意图\",\"error\":\"错误信息\"}";
        db.pluginIdePromptCreate(stage, stage, builtinPrompt(stage), stageDescription(stage),
                                 vars, "[]", "builtin", 0, "active", actor, id, err);
    }
}

bool activePrompt(AdminDb& db, const std::string& stage, const std::string& actor,
                  ActivePrompt& out, std::string& err) {
    seedIfEmpty(db, actor);
    std::string js;
    bool found = false;
    if (!db.pluginIdePromptActive(stage, js, found)) {
        err = "读取提示词失败";
        return false;
    }
    if (!found) {
        // 没有 active 时退而取该 stage 最新一条（如被全部归档）
        std::string list;
        if (db.pluginIdePromptList(stage, "", 1, 1, list)) {
            json lj = json::parse(list, nullptr, false);
            if (lj.is_object() && lj.contains("items") && lj["items"].is_array() &&
                !lj["items"].empty()) {
                js = lj["items"][0].dump();
                found = true;
            }
        }
    }
    if (!found) {
        err = "没有可用的提示词: " + stage;
        return false;
    }
    json j = json::parse(js, nullptr, false);
    if (!j.is_object()) {
        err = "提示词数据损坏";
        return false;
    }
    out.id = j.value("id", 0LL);
    out.version = j.value("version", 0);
    out.stage = stage;
    out.name = j.value("name", std::string());
    out.content = j.value("content", std::string());
    if (out.content.empty()) {
        out.content = builtinPrompt(stage);
    }
    return true;
}

std::string render(const std::string& tpl, const std::map<std::string, std::string>& vars) {
    std::string out = tpl;
    for (const auto& kv : vars) {
        std::string key = "{{" + kv.first + "}}";
        size_t pos = 0;
        while ((pos = out.find(key, pos)) != std::string::npos) {
            out.replace(pos, key.size(), kv.second);
            pos += kv.second.size();
        }
    }
    return out;
}

} // namespace pluginideprompt

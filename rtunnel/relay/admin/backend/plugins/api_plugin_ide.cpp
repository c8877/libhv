// 插件 IDE：三类宿主框架目录、表单规格分析预览、项目草稿 CRUD 与项目包下载。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "ai/ai_internal.hpp"
#include "plugins/plugin_ide.hpp"
#include "plugins/plugin_ide_ai.hpp"
#include "plugins/plugin_ide_compile.hpp"
#include "plugins/plugin_ide_mode.hpp"
#include "plugins/plugin_ide_pipeline.hpp"
#include "plugins/plugin_ide_evaluation.hpp"
#include "plugins/plugin_ide_prompts.hpp"
#include "plugins/plugin_publish.hpp"
#include "plugins/plugin_meta.hpp"
#include "core/hash_util.hpp"
#include "common/fs_util.hpp"
#include "plugins/plugin_repo.hpp"
#include "plugins/plugin_service.hpp"
#include "common/sha256.hpp"
#include "hv/base64.h"

#include "cpputil/json.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::string js(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}

bool jb(const json& j, const char* k, bool def = false) {
    if (!j.is_object() || !j.contains(k)) return def;
    if (j[k].is_boolean()) return j[k].get<bool>();
    if (j[k].is_number()) return j[k].get<double>() != 0;
    return def;
}

bool canManageAll(const AdminDeps& d, const AdminActor& a) {
    return a.super || hasPermIn(d, "plugin.write");
}

bool loadTaxonomy(const AdminDeps& d, pluginplatform::Taxonomy& tax) {
    std::string out;
    if (!d.db->pluginTaxonomyJson(out)) return false;
    json j = json::parse(out, nullptr, false);
    if (!j.is_object()) return false;
    if (j.contains("types") && j["types"].is_array()) {
        for (const auto& t : j["types"]) {
            if (!t.is_object() || !jb(t, "enabled", true)) continue;
            std::string key = js(t, "key");
            if (!key.empty()) tax.types.push_back(key);
        }
    }
    if (j.contains("categories") && j["categories"].is_array()) {
        for (const auto& c : j["categories"]) {
            if (!c.is_object() || !jb(c, "enabled", true)) continue;
            std::string key = js(c, "key");
            if (!key.empty()) tax.cat_type[key] = js(c, "type_key");
        }
    }
    return true;
}

json filesJson(const std::vector<pluginide::File>& files) {
    json arr = json::array();
    for (const auto& f : files) {
        arr.push_back(json{{"path", f.path}, {"content", f.content}, {"mode", f.mode},
                           {"lang", f.lang}, {"size", (long long)f.content.size()}});
    }
    return arr;
}

bool loadProject(const AdminDeps& d, long long id, json& p, bool& found) {
    found = false;
    std::string out;
    bool ok = d.db->pluginIdeProjectGet(id, out, found);
    if (!ok) return false;
    if (!found) return true;
    p = json::parse(out, nullptr, false);
    return p.is_object();
}

bool projectAllowed(const AdminDeps& d, const AdminActor& a, const json& p) {
    if (canManageAll(d, a)) return true;
    long long owner = p.value("owner_user_id", 0LL);
    return a.id > 0 && owner == a.id;
}

long long projectId(const HttpContextPtr& ctx) {
    return atoll(ctx->param("id").c_str());
}

bool ideAutoPublishRequested(const json& req) {
    if (reqBool(req, "revise", false) || reqBool(req, "no_publish", false)) return false;
    if (req.contains("publish") && req["publish"].is_boolean() && !req["publish"].get<bool>())
        return false;
    return true;
}

bool ideAutoDeployRequested(const json& req) {
    if (!ideAutoPublishRequested(req) || reqBool(req, "no_deploy", false)) return false;
    if (req.contains("deploy") && req["deploy"].is_boolean() && !req["deploy"].get<bool>())
        return false;
    return true;
}

void recordIdeEvent(const AdminDeps& d, long long project_id, const std::string& actor,
                    const std::string& source, const std::string& kind, const std::string& title,
                    int step, const json& detail, const json& snapshot);

std::string ideAiTrim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

json parseIdeJson(const std::string& text) {
    size_t a = text.find('{');
    size_t b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return json::object();
    json j = json::parse(text.substr(a, b - a + 1), nullptr, false);
    return j.is_discarded() || !j.is_object() ? json::object() : j;
}

// refine 时模型只返回变更字段即可，缺省字段沿用当前 spec（含嵌套对象），避免重写整份界面与描述。
void fillSpecFromCurrent(json& raw, const json& cur) {
    if (!raw.is_object() || !cur.is_object()) return;
    for (auto it = cur.begin(); it != cur.end(); ++it) {
        if (!raw.contains(it.key()) || raw[it.key()].is_null()) {
            raw[it.key()] = it.value();
        } else if (raw[it.key()].is_object() && it.value().is_object()) {
            fillSpecFromCurrent(raw[it.key()], it.value());
        }
    }
}

std::string ideAiDump(const json& j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

// 启用字典 + 精简上下文：模型只能选这里给出的类型/分类；标签可参考已有标签但可新增。
bool buildIdeAiContext(const AdminDeps& d, json& compact, pluginplatform::Taxonomy& tax) {
    std::string tx;
    if (!d.db->pluginTaxonomyJson(tx)) return false;
    json tj = json::parse(tx, nullptr, false);
    if (!tj.is_object()) return false;
    compact = json::object();
    json types = json::array(), cats = json::array(), tags = json::array();
    if (tj.contains("types") && tj["types"].is_array()) {
        for (const auto& t : tj["types"]) {
            if (!t.is_object() || !jb(t, "enabled", true)) continue;
            std::string key = js(t, "key");
            if (key.empty()) continue;
            tax.types.push_back(key);
            types.push_back(json{{"key", key}, {"name", js(t, "name", key)},
                                 {"description", js(t, "description")}});
        }
    }
    if (tj.contains("categories") && tj["categories"].is_array()) {
        for (const auto& c : tj["categories"]) {
            if (!c.is_object() || !jb(c, "enabled", true)) continue;
            std::string key = js(c, "key");
            std::string tk = js(c, "type_key");
            if (key.empty() || tk.empty()) continue;
            tax.cat_type[key] = tk;
            cats.push_back(json{{"key", key}, {"type_key", tk}, {"name", js(c, "name", key)},
                                {"description", js(c, "description")}});
        }
    }
    if (tj.contains("tags") && tj["tags"].is_array()) {
        for (const auto& t : tj["tags"]) {
            if (tags.size() >= 80) break;
            if (!t.is_object()) continue;
            std::string tag = js(t, "tag");
            if (tag.empty()) continue;
            tags.push_back(tag);
        }
    }
    compact["types"] = types;
    compact["categories"] = cats;
    compact["tags"] = tags;
    return true;
}

std::string ideAiSystemPrompt() {
    return
        "你是 rtunnel 插件 IDE 的方案设计助手。用户给出自然语言需求，你负责把它整理成一个完整、"
        "可直接生成项目并通过插件 IDE 校验的插件规格（spec）。\n"
        "只输出一个 JSON 对象，不要 markdown 代码块，不要前后解释。输出格式：\n"
        "{\"summary\":\"中文摘要，<=80字\",\"notes\":[\"关键假设或需人工确认的事项，最多3条\"],\"spec\":{...}}\n\n"
        "spec 必须完整包含以下字段（字段名和类型严格一致）：\n"
        "{\n"
        "  \"kind\": \"agent|relay|client\",\n"
        "  \"plugin\": {\"id\":\"小写字母开头2-40位，仅a-z0-9_-\",\"name\":\"显示名\",\"version\":\"0.1.0\","
        "\"arch\":\"all\",\"description\":\"<=500字\",\"publisher\":\"\",\"type\":\"taxonomy 里的类型 key\","
        "\"category\":\"taxonomy 里属于该类型的分类 key\",\"tags\":[\"<=8个\"],\"keywords\":[\"<=16个\"],"
        "\"license\":\"MIT\",\"host_min\":\"1.6.220\",\"default_enabled\":false,"
        "\"changelog\":\"首个版本：...\"},\n"
        "  \"requirements\": {\"background\":\"\",\"goal\":\"\",\"users\":\"\",\"inputs\":\"\",\"outputs\":\"\","
        "\"non_goals\":\"\",\"constraints\":\"\",\"acceptance\":\"\",\"scenarios\":[\"...\"]},\n"
        "  \"capabilities\": {\"root_call\":false,\"background\":false,\"persist_data\":false,\"stream\":false},\n"
        "  \"ops\": [{\"name\":\"snake_case\",\"title\":\"中文标题\",\"description\":\"做什么\",\"write\":false,"
        "\"timeout_ms\":9000,\"params\":[{\"name\":\"snake_case\",\"type\":\"string|number|boolean|select|array|object\","
        "\"desc\":\"\",\"required\":false}],\"returns\":[{\"key\":\"snake_case\","
        "\"type\":\"string|number|boolean|select|array|object\",\"desc\":\"\"}]}],\n"
        "  \"ui\": {\"order\":100,\"category\":\"中文分组名（如 工具/运维/网络）\",\"title\":\"页面标题\",\"cards\":[...]},\n"
        "  \"verification\": {\"notes\":\"\",\"scenarios\":[{\"name\":\"\",\"steps\":[\"...\"],\"expected\":\"\"}]}\n"
        "}\n\n"
        "规则：\n"
        "1. 只能使用 context.taxonomy 里启用的 type 与 category key，且 category 必须归属该 type；"
        "ui.category 是中文显示分组名，不是字典 key。\n"
        "2. plugin.publisher 固定为空字符串 \"\"（发布前由用户选择自己所属的开发者），不要写 official 或杜撰 devkey；"
        "plugin.id 不要用 demo-hello 之类常见占位名；plugin.description 写清能力与边界，<=500 字。"
        "tags/keywords 每项 2-20 字符，只允许小写字母、数字、中文、短横线和点；路径与代码字段写在需求或操作描述里。\n"
        "3. requirements 全部使用中文并有实质内容：background/goal/users/inputs/outputs/non_goals/constraints/"
        "acceptance 都要填，scenarios 2-4 条业务场景；verification.scenarios 2-4 条，含 name/steps/expected。\n"
        "4. ops 必须 1-6 个，覆盖需求但不要凑数；name 小写字母开头、a-z0-9_、<=40 位且互不重复；"
        "title <=80 字，description <=500 字，timeout_ms 在 100-120000；params/returns 各 <=20，desc <=200 字。"
        "只有会改变状态/写入数据/执行动作的 op 才写 write=true，纯查询写 false。"
        "select 参数可以附加 options:[{\"label\":\"\",\"value\":\"\"}]。\n"
        "5. 一般使用 ui.cards 1-4 张；需求指定页签 ID/名称或需要多页签时使用 ui.nav:[{id,label,cards:[...]}]，不要依赖默认页签。"
        "需求指定的操作标题、超时、展示顺序、卡片字段、列宽、格式、空态、刷新和联动都是验收项，逐项写进规格，不用通用默认值覆盖。"
        "卡片 id 小写字母开头、a-z0-9-、<=40 位且唯一，title <=80 字；每张卡片只能引用 ops 里已声明的 op：\n"
        "   - kv: {\"id\":\"overview\",\"type\":\"kv\",\"title\":\"概览\",\"load\":\"<只读op>\",\"columns\":2,"
        "\"items\":[{\"label\":\"名称\",\"key\":\"<返回字段名>\",\"format\":\"mono|tag|bytes|kbytes|duration|bool|percent|progress\"}]}；"
        "items 至少 1 项，展示 load op 的返回字段。\n"
        "   - table: {\"id\":\"list\",\"type\":\"table\",\"title\":\"列表\",\"load\":\"<只读op>\",\"data_path\":\"rows\","
        "\"columns\":[{\"key\":\"name\",\"label\":\"名称\",\"format\":\"mono|tag|bytes|kbytes|duration|bool|percent|progress|ms|time\","
        "\"min_width\":160,\"warn_at\":80,\"danger_at\":90}],\"select\":\"single|multi\",\"select_key\":\"<行键>\",\"auto_select\":true}；"
        "columns 至少 1 列，key 对应 load op 的返回字段；需要点击行联动下方卡片时用 select/select_key/auto_select。\n"
        "   - form: {\"id\":\"run\",\"type\":\"form\",\"title\":\"执行\",\"submit\":\"<写op或带参读op>\","
        "\"submit_text\":\"执行\",\"show_result\":true,\"result_title\":\"执行结果\",\"confirm\":\"可选\","
        "\"fields\":[{\"key\":\"snake_case\",\"label\":\"\",\"type\":\"text|textarea|number|switch|select|radio|checkbox|date|time\","
        "\"required\":false,\"hint\":\"\",\"options\":[{\"label\":\"\",\"value\":\"\"}]}]}；fields 至少 1 项，select/radio 必须给 options，"
        "危险/破坏性操作必须写 confirm。\n"
        "   - text: {\"id\":\"output\",\"type\":\"text\",\"title\":\"输出\",\"load\":\"<只读op>\",\"key\":\"<返回字段名>\","
        "\"plain\":true,\"hide_when_empty\":true}\n"
        "   - actions: {\"id\":\"ops\",\"type\":\"actions\",\"title\":\"操作\",\"items\":[{\"label\":\"\",\"op\":\"<写op>\","
        "\"confirm\":\"\",\"danger\":false,\"params\":{}}]}；items 至少 1 项。\n"
        "   - fs: {\"id\":\"files\",\"type\":\"fs\",\"title\":\"文件管理\",\"sub\":\"\",\"path_from_sel\":\"<table 的 select_key>\",\"span\":2}；"
        "复用宿主文件管理卡片，不绑定 op，path_from_sel 用表格选中行的字段（如挂载点）。\n"
        "   - console: {\"id\":\"diag\",\"type\":\"console\",\"title\":\"诊断\",\"submit\":\"<op>\",\"submit_text\":\"执行\","
        "\"fields\":[...],\"result_path\":\"text\",\"empty\":\"没有输出\"} 或把 submit 换成 load 绑定只读 op；result_path 指向结果中的文本字段。\n"
        "   展示数据用 kv/table/text 绑定只读 op；触发动作/提交用 form/actions/console 绑定对应 op。\n"
        "6. capabilities：root_call 与 stream 只能用于 agent，且仅当需求明确要求 root 特权操作或流式传输时才为 true；"
        "relay/client 一律 false，不要因为“可能有用”而打开。background 仅长任务/后台作业为 true；"
        "persist_data 仅在需要把数据保存到插件 data_dir 时为 true。\n"
        "7. 不要编造不存在的宿主 API：op 只描述输入、输出与业务效果；宿主提供的能力以 context.hosts 为准。\n"
        "8. mode=generate：按 intent 全新设计；kind_hint 只是倾向，需求明显更适合其他宿主时可以调整，并在 notes 说明。\n"
        "9. mode=refine：以 current_spec 为基础按 intent 增改；保留已存在的 id、name、op 名称与正确内容，"
        "不要无故重命名或删除已有功能；补齐缺失字段、修正卡片与 op 绑定不一致、修正字典 key；"
        "spec 可以只返回需要变更的字段，未返回的字段由服务端沿用 current_spec（要改源码必须返回 spec.source）。"
        "若 intent 为空则完善草稿（补全需求/验证/缺失界面，修正不一致）。\n"
        "10. 宁简勿滥：不要为凑数添加无意义 op 或卡片；所有内容要适合直接落入表单供人继续编辑。";
}

void handleHosts(const AdminDeps& d, const HttpContextPtr& ctx) {
    (void)d;
    apiJson(ctx, json{{"ok", true}, {"data", pluginide::hostCatalog()}});
}

void handleAnalyze(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    json raw = (req.contains("spec") && req["spec"].is_object()) ? req["spec"] : req;
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, err.empty() ? "spec 校验失败" : err);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"spec", spec}, {"analysis", analysis},
                                    {"files", filesJson(files)}}}});
}

void handleProjectsList(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    long long owner = 0;
    if (!canManageAll(d, a)) owner = a.id;
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::string out;
    if (!d.db->pluginIdeProjectList(ctx->param("q"), ctx->param("kind"), owner, page, page_size, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询项目列表失败");
        return;
    }
    json j = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", j.is_object() ? j : json::object()}});
}

void handleProjectCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    json raw = (req.contains("spec") && req["spec"].is_object()) ? req["spec"] : req;
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, err.empty() ? "spec 校验失败" : err);
        return;
    }
    std::string plugin_id = spec["plugin"].value("id", std::string());
    std::string kind = spec.value("kind", std::string("agent"));
    std::string project_name = reqStr(req, "project_name");
    if (project_name.empty()) {
        std::string nm = js(spec["plugin"], "name");
        project_name = nm.empty() ? plugin_id : nm;
    }
    AdminActor a = currentActorSnapshot();
    long long id = 0;
    if (!d.db->pluginIdeProjectCreate(a.id, a.username, kind, plugin_id, project_name, spec.dump(),
                                      id, err)) {
        apiBad(ctx, err.empty() ? "创建 IDE 项目失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.create",
               "id=" + std::to_string(id) + " plugin=" + kind + "/" + plugin_id +
                   " name=" + project_name);
    recordIdeEvent(d, id, a.username, "backend", "project.create", "创建项目与初始方案", 0,
                   json{{"project_name", project_name}, {"kind", kind}, {"plugin_id", plugin_id}},
                   spec);
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"id", id}, {"kind", kind}, {"plugin_id", plugin_id},
                                    {"project_name", project_name}, {"spec", spec},
                                    {"analysis", analysis}}}});
}

void handleProjectGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权访问该项目");
        return;
    }
    json stored = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    if (jb(p, "evaluation") && stored.empty()) {
        long long history_count = 0;
        d.db->pluginIdeEventCount(id, history_count);
        apiJson(ctx, json{{"ok", true}, {"data", json{{"id", p.value("id", 0LL)},
                                      {"owner_user_id", p.value("owner_user_id", 0LL)},
                                      {"owner_username", js(p, "owner_username")},
                                      {"kind", js(p, "kind", "agent")},
                                      {"plugin_id", js(p, "plugin_id")},
                                      {"project_name", js(p, "project_name")},
                                      {"created_ms", p.value("created_ms", 0LL)},
                                      {"updated_ms", p.value("updated_ms", 0LL)},
                                      {"history_count", history_count}, {"evaluation", true},
                                      {"spec", json::object()}, {"analysis", json::object()},
                                      {"files", json::array()}}}});
        return;
    }
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(stored, tax, spec, analysis, err)) {
        apiBad(ctx, "已保存的 spec 不再通过校验: " + err);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    long long history_count = 0;
    d.db->pluginIdeEventCount(id, history_count);
    json data{{"id", p.value("id", 0LL)},
              {"owner_user_id", p.value("owner_user_id", 0LL)},
              {"owner_username", js(p, "owner_username")},
              {"kind", spec.value("kind", std::string("agent"))},
              {"plugin_id", spec["plugin"].value("id", std::string())},
              {"project_name", js(p, "project_name")},
              {"created_ms", p.value("created_ms", 0LL)},
              {"updated_ms", p.value("updated_ms", 0LL)},
              {"history_count", history_count},
              {"evaluation", jb(p, "evaluation")},
              {"spec", spec},
              {"analysis", analysis},
              {"files", filesJson(files)}};
    apiJson(ctx, json{{"ok", true}, {"data", data}});
}

void handleProjectUpdate(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权修改该项目");
        return;
    }
    if (jb(p, "evaluation")) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "只读盲测项目不能修改");
        return;
    }
    json req = reqBodyObj(ctx);
    int ui_step = 0;
    if (req.contains("step") && req["step"].is_number_integer()) {
        ui_step = req["step"].get<int>();
        if (ui_step < 0 || ui_step > 4) ui_step = 0;
    }
    json raw;
    if (req.contains("spec") && req["spec"].is_object()) raw = req["spec"];
    else if (req.contains("plugin") || req.contains("ops") || req.contains("ui") ||
             req.contains("requirements"))
        raw = req;
    else raw = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, err.empty() ? "spec 校验失败" : err);
        return;
    }
    std::string plugin_id = spec["plugin"].value("id", std::string());
    std::string kind = spec.value("kind", std::string("agent"));
    std::string project_name = req.contains("project_name") ? reqStr(req, "project_name")
                                                             : js(p, "project_name");
    if (project_name.empty()) {
        std::string nm = js(spec["plugin"], "name");
        project_name = nm.empty() ? plugin_id : nm;
    }
    if (!d.db->pluginIdeProjectUpdate(id, kind, plugin_id, project_name, spec.dump(), err)) {
        if (err == "项目不存在") apiNotFound(ctx, err);
        else apiBad(ctx, err.empty() ? "更新 IDE 项目失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.update",
               "id=" + std::to_string(id) + " plugin=" + kind + "/" + plugin_id +
                   " name=" + project_name);
    recordIdeEvent(d, id, a.username, "backend", "project.update", "保存草稿", ui_step,
                   json{{"project_name", project_name}, {"kind", kind}, {"plugin_id", plugin_id}},
                   spec);
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"id", id}, {"kind", kind}, {"plugin_id", plugin_id},
                                    {"project_name", project_name}, {"spec", spec},
                                    {"analysis", analysis}}}});
}

void handleProjectDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权删除该项目");
        return;
    }
    std::string err;
    if (!d.db->pluginIdeProjectDelete(id, err)) {
        if (err == "项目不存在") apiNotFound(ctx, err);
        else if (err == "项目有进行中的开发任务" || err == "项目是只读盲测项目")
            apiError(ctx, HTTP_STATUS_CONFLICT, err);
        else apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "删除失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.delete",
               "id=" + std::to_string(id) + " plugin=" + js(p, "kind") + "/" + js(p, "plugin_id") +
                   " name=" + js(p, "project_name"));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"id", id}}}});
}

void handleProjectDownload(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权下载该项目");
        return;
    }
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json raw = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, "项目 spec 校验失败: " + err);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    std::string plugin_id = spec["plugin"].value("id", std::string());
    std::string tar_gz, filename;
    if (!pluginide::packageProject(plugin_id, files, tar_gz, filename, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "打包失败" : err);
        return;
    }
    std::string sha = rtutil::sha256Hex(tar_gz);
    ctx->response->content_type = APPLICATION_OCTET_STREAM;
    ctx->response->headers["Content-Type"] = "application/gzip";
    ctx->response->headers["Content-Disposition"] = "attachment; filename=\"" + filename + "\"";
    ctx->response->headers["X-Package-SHA256"] = sha;
    ctx->response->headers["Cache-Control"] = "no-store";
    ctx->send(tar_gz);
    writeAudit(d, a.username, "plugin.ide.download",
               "id=" + std::to_string(id) + " plugin=" + js(p, "kind") + "/" + plugin_id +
                   " file=" + filename + " sha256=" + sha);
    recordIdeEvent(d, id, a.username, "backend", "project.download", "下载项目包", 4,
                   json{{"filename", filename}, {"sha256", sha}, {"size", (long long)tar_gz.size()}},
                   json());
}


bool validEventKind(const std::string& k) {
    if (k.empty() || k.size() > 40) return false;
    if (!(k[0] >= 'a' && k[0] <= 'z')) return false;
    for (char c : k) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                  c == '-';
        if (!ok) return false;
    }
    return true;
}

bool validEventSource(const std::string& s) {
    return s == "ui" || s == "ai" || s == "api" || s == "backend";
}

void recordIdeEvent(const AdminDeps& d, long long project_id, const std::string& actor,
                    const std::string& source, const std::string& kind, const std::string& title,
                    int step, const json& detail, const json& snapshot) {
    std::string out, err;
    std::string snap = snapshot.is_object() || snapshot.is_array()
                           ? snapshot.dump(-1, ' ', false, json::error_handler_t::replace)
                           : std::string();
    d.db->pluginIdeEventAppend(project_id, actor, source, kind, title, step,
                               detail.dump(-1, ' ', false, json::error_handler_t::replace), snap, out,
                               err);
}

void handleProjectMessagesList(const AdminDeps& d, const HttpContextPtr& ctx) {
    const long long id = projectId(ctx);
    if (id <= 0) { apiNotFound(ctx, "项目不存在"); return; }
    const AdminActor a = currentActorSnapshot();
    json p; bool found = false;
    if (!loadProject(d, id, p, found)) { apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败"); return; }
    if (!found) { apiNotFound(ctx, "项目不存在"); return; }
    if (!projectAllowed(d, a, p)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权查看该项目会话"); return; }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    std::string out;
    if (!d.db->pluginIdeMessageList(id, page, page_size, ctx->param("order") == "desc", out)) { apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询项目会话失败"); return; }
    json data = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", data.is_object() ? data : json::object()}});
}

void handleProjectMessageAttachment(const AdminDeps& d, const HttpContextPtr& ctx) {
    const long long id = projectId(ctx), mid = atoll(ctx->param("message_id").c_str()), aid = atoll(ctx->param("attachment_id").c_str());
    if (id <= 0 || mid <= 0 || aid <= 0) { apiNotFound(ctx, "截图不存在"); return; }
    const AdminActor a = currentActorSnapshot();
    json p; bool found = false;
    if (!loadProject(d, id, p, found)) { apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败"); return; }
    if (!found) { apiNotFound(ctx, "项目不存在"); return; }
    if (!projectAllowed(d, a, p)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权查看该项目截图"); return; }
    std::string mime, bytes;
    if (!d.db->pluginIdeMessageAttachmentGet(id, mid, aid, a.id, canManageAll(d, a), mime, bytes)) { apiNotFound(ctx, "截图不存在"); return; }
    ctx->setContentType(mime.c_str());
    ctx->response->headers["Cache-Control"] = "private, no-store";
    ctx->response->headers["X-Content-Type-Options"] = "nosniff";
    ctx->send(bytes);
}

void handleProjectMessageAppend(const AdminDeps& d, const HttpContextPtr& ctx) {
    const long long id = projectId(ctx);
    if (id <= 0) { apiNotFound(ctx, "项目不存在"); return; }
    const AdminActor a = currentActorSnapshot();
    json p; bool found = false;
    if (!loadProject(d, id, p, found)) { apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败"); return; }
    if (!found) { apiNotFound(ctx, "项目不存在"); return; }
    if (!projectAllowed(d, a, p)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权写入该项目会话"); return; }
    const json req = reqBodyObj(ctx);
    if (reqStr(req, "role") != "user") { apiBad(ctx, "前端只能追加 user 会话消息"); return; }
    const std::string requested_kind = reqStr(req, "kind");
    const std::string requested_source = reqStr(req, "source", "ui");
    if (!requested_kind.empty() && requested_kind != "chat") { apiBad(ctx, "会话消息 kind 不合法"); return; }
    if (requested_source != "ui") { apiBad(ctx, "前端只能写入 ui 会话消息"); return; }
    const std::string text = ideAiTrim(reqStr(req, "text"));
    const json entries = req.value("images", json::array());
    if (!entries.is_array() || entries.size() > AdminDb::kReviewImageCount) { apiBad(ctx, "images 必须是最多 6 张截图的数组"); return; }
    std::vector<AdminDb::ReviewImage> images;
    size_t total_image_bytes = 0;
    for (const auto& entry : entries) {
        if (!entry.is_object()) { apiBad(ctx, "截图格式不合法"); return; }
        AdminDb::ReviewImage image;
        image.mime = reqStr(entry, "image_mime");
        const std::string encoded = reqStr(entry, "image_base64");
        if (encoded.empty() || encoded.size() > (AdminDb::kReviewImageBytes + 2u) / 3u * 4u || encoded.size() % 4u ||
            encoded.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != std::string::npos) { apiBad(ctx, "截图编码不合法或超过 8 MiB"); return; }
        image.bytes = hv::Base64Decode(encoded.c_str(), (unsigned)encoded.size());
        image.annotations = entry.value("annotations", json::array());
        if (image.bytes.empty() || image.bytes.size() > AdminDb::kReviewImageBytes || !pluginsvc::validReviewAnnotations(image.annotations) ||
            !pluginsvc::imageMeta(image.bytes, image.mime, image.width, image.height)) { apiBad(ctx, "只支持有效的 PNG/JPEG/WebP 图片和合法红框"); return; }
        total_image_bytes += image.bytes.size();
        if (total_image_bytes > AdminDb::kReviewTotalBytes) { apiBad(ctx, "截图总大小不能超过 16 MiB"); return; }
        images.push_back(std::move(image));
    }
    if (text.empty() && images.empty()) { apiBad(ctx, "请输入需求或粘贴截图"); return; }
    json meta = req.value("meta", json::object());
    if (!meta.is_object()) meta = json::object();
    std::string out, err;
    if (!d.db->pluginIdeMessageAppend(id, a.id, "user", "ui", "chat", text, meta, &images, out, err)) { apiError(ctx, HTTP_STATUS_CONFLICT, err.empty() ? "写入会话失败" : err); return; }
    json item = json::parse(out, nullptr, false);
    writeAudit(d, a.username, "plugin.ide.message", "project=" + std::to_string(id));
    apiJson(ctx, json{{"ok", true}, {"data", item.is_object() ? item : json::object()}});
}

void handleProjectEventsList(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权查看该项目历史");
        return;
    }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    bool order_asc = ctx->param("order") == "asc";
    std::string out;
    if (!d.db->pluginIdeEventList(id, page, page_size, order_asc, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询开发历史失败");
        return;
    }
    json j = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", j.is_object() ? j : json::object()}});
}

void handleProjectEventGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    long long eid = atoll(ctx->param("eid").c_str());
    if (id <= 0 || eid <= 0) {
        apiNotFound(ctx, "历史记录不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权查看该项目历史");
        return;
    }
    std::string out;
    bool ev_found = false;
    if (!d.db->pluginIdeEventGet(id, eid, out, ev_found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取历史详情失败");
        return;
    }
    if (!ev_found) {
        apiNotFound(ctx, "历史记录不存在");
        return;
    }
    json ev = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", ev.is_object() ? ev : json::object()}});
}

void handleProjectEventsAppend(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权记录该项目历史");
        return;
    }
    json req = reqBodyObj(ctx);
    json items = json::array();
    if (req.contains("items") && req["items"].is_array()) items = req["items"];
    else items.push_back(req);
    if (items.empty() || items.size() > 20) {
        apiBad(ctx, "items 需为 1-20 条事件");
        return;
    }
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    struct Item {
        std::string source, kind, title, detail_json, snapshot_json;
        int step = 0;
    };
    std::vector<Item> prepared;
    for (const auto& it : items) {
        if (!it.is_object()) {
            apiBad(ctx, "事件必须是对象");
            return;
        }
        Item one;
        one.kind = js(it, "kind");
        if (!validEventKind(one.kind)) {
            apiBad(ctx, "事件 kind 非法（需为小写字母开头、仅含 a-z0-9._-，≤40 字符）");
            return;
        }
        one.source = js(it, "source", "ui");
        if (!validEventSource(one.source)) {
            apiBad(ctx, "事件 source 只能是 ui / ai / api / backend");
            return;
        }
        one.title = js(it, "title");
        if (one.title.size() > 360) {
            apiBad(ctx, "事件 title 过长（上限 360 字节）");
            return;
        }
        if (it.contains("step")) {
            if (!it["step"].is_number_integer()) {
                apiBad(ctx, "事件 step 必须是 0-4 整数");
                return;
            }
            one.step = it["step"].get<int>();
            if (one.step < 0 || one.step > 4) {
                apiBad(ctx, "事件 step 必须在 0-4 之间");
                return;
            }
        }
        json detail = it.contains("detail") ? it["detail"] : json::object();
        if (!detail.is_object()) {
            apiBad(ctx, "事件 detail 必须是对象");
            return;
        }
        one.detail_json = detail.dump(-1, ' ', false, json::error_handler_t::replace);
        if (one.detail_json.size() > 64 * 1024) {
            apiBad(ctx, "事件 detail 过大（上限 64KB）");
            return;
        }
        const json* rawSpec = nullptr;
        if (it.contains("spec") && !it["spec"].is_null()) {
            if (!it["spec"].is_object()) {
                apiBad(ctx, "事件 spec 必须是对象");
                return;
            }
            rawSpec = &it["spec"];
        } else if (it.contains("snapshot") && !it["snapshot"].is_null()) {
            if (!it["snapshot"].is_object()) {
                apiBad(ctx, "事件 snapshot 必须是对象");
                return;
            }
            rawSpec = &it["snapshot"];
        }
        if (rawSpec) {
            std::string cand = rawSpec->dump(-1, ' ', false, json::error_handler_t::replace);
            if (cand.size() > 512 * 1024) {
                apiBad(ctx, "事件快照过大（上限 512KB）");
                return;
            }
            json norm, analysis;
            std::string nerr;
            if (pluginide::normalizeSpec(*rawSpec, tax, norm, analysis, nerr)) {
                one.snapshot_json = norm.dump(-1, ' ', false, json::error_handler_t::replace);
            } else {
                one.snapshot_json = cand;
            }
            if (one.snapshot_json.size() > 512 * 1024) {
                apiBad(ctx, "事件快照过大（上限 512KB）");
                return;
            }
        }
        prepared.push_back(std::move(one));
    }
    json events = json::array();
    int dedup = 0;
    for (const auto& one : prepared) {
        std::string out, err;
        if (!d.db->pluginIdeEventAppend(id, a.username, one.source, one.kind, one.title, one.step,
                                        one.detail_json, one.snapshot_json, out, err)) {
            if (err == "项目不存在") apiNotFound(ctx, err);
            else apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "记录开发历史失败" : err);
            return;
        }
        json ev = json::parse(out, nullptr, false);
        if (ev.is_object() && ev.value("dedup", false)) {
            ++dedup;
            continue;
        }
        if (ev.is_object()) events.push_back(ev);
    }
    std::string kinds;
    for (const auto& one : prepared) {
        if (!kinds.empty()) kinds += ",";
        kinds += one.kind;
        if (kinds.size() > 160) break;
    }
    writeAudit(d, a.username, "plugin.ide.events",
               "id=" + std::to_string(id) + " n=" + std::to_string((int)events.size()) +
                   " dedup=" + std::to_string(dedup) + " kinds=" + kinds);
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"events", events},
                                    {"count", (int)events.size()},
                                    {"dedup", dedup}}}});
}

bool promptStageValid(const std::string& stage) {
    for (const auto& s : pluginideprompt::stages())
        if (s == stage) return true;
    return false;
}

std::string stateDirForIde(const AdminDeps& d) {
    std::string s = d.cfg ? d.cfg->db_path : std::string();
    size_t slash = s.find_last_of('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return s.substr(0, slash);
}

bool actorOwnsDevidIde(const AdminDeps& d, const AdminActor& a, const std::string& devid) {
    if (devid.empty()) return false;
    if (a.is_client) {
        long long t = 0;
        if (d.db == nullptr || !d.db->deviceTenant(devid, t) || t != a.tenant_id) return false;
    }
    if (a.super || a.all_devices) return true;
    return a.devices.count(devid) > 0;
}

bool ideDeviceKnown(const AdminDeps& d, const std::string& devid) {
    if (devid.empty()) return false;
    if (d.db != nullptr) {
        std::vector<DeviceMeta> metas;
        if (d.db->resDevicesMetaList(metas)) {
            for (const auto& m : metas) {
                if (m.devid == devid) return true;
            }
        }
    }
    bool found = false;
    if (d.relay != nullptr) {
        callRelayVia(d, [&]() {
            for (const auto& b : d.relay->deviceBriefs()) {
                if (b.devid == devid) { found = true; break; }
            }
            return std::string("1");
        });
    }
    return found;
}

void migrateIdeTargetModes(json& target) { pluginidemode::migrate(target); }

json collectIdeTarget(const json& req, bool has_top_level_mode = true) {
    json target = json::object();
    if (req.contains("target") && req["target"].is_object()) target = req["target"];
    auto take = [&](const char* k) {
        if (!req.is_object() || !req.contains(k)) return;
        const auto it = target.find(k);
        if (it == target.end() || it->is_null() || (it->is_string() && it->get<std::string>().empty()))
            target[k] = req[k];
    };
    take("devid");
    take("agent");
    take("model");
    // /api/v1/plugin-ide/ai 顶层 mode 是 generate|refine，不能让顶层值覆盖 target.mode（工作模式）。
    if (has_top_level_mode) take("mode");
    take("permission_mode");
    take("timeout_ms");
    migrateIdeTargetModes(target);
    return target;
}

int handleIdeAi(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (!hasPermIn(d, "ai.chat")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 ai.chat 权限才能使用 AI 辅助开发");
        return (int)ctx->response->status_code;
    }
    AdminActor snap = currentActorSnapshot();
    std::string actor_label = currentActorLabel();
    if (actor_label.empty()) actor_label = "anonymous";
    json req = reqBodyObj(ctx);
    std::string mode = ideAiTrim(reqStr(req, "mode", "generate"));
    if (mode.empty()) mode = "generate";
    if (mode != "generate" && mode != "refine") {
        apiBad(ctx, "mode 只能是 generate 或 refine");
        return (int)ctx->response->status_code;
    }
    std::string stage = ideAiTrim(reqStr(req, "stage", "generate"));
    if (stage.empty()) stage = "generate";
    if (!promptStageValid(stage) || stage == "iterate") {
        apiBad(ctx, "stage 只能是 generate/develop/debug/compile_fix/verify");
        return (int)ctx->response->status_code;
    }
    std::string intent = clampText(ideAiTrim(reqStr(req, "intent")), 3000);
    json current = req.contains("spec") && req["spec"].is_object() ? req["spec"] : json::object();
    if (mode == "generate" && stage == "generate" && intent.empty()) {
        apiBad(ctx, "请先描述插件需求（intent）");
        return (int)ctx->response->status_code;
    }
    if (mode == "refine" && current.empty()) {
        apiBad(ctx, "完善当前方案需要提供 spec");
        return (int)ctx->response->status_code;
    }
    if (stage != "generate" && current.empty()) {
        apiBad(ctx, "该阶段需要提供当前 spec");
        return (int)ctx->response->status_code;
    }
    if (current.dump().size() > 400 * 1024) {
        apiBad(ctx, "当前方案过大，请精简后再让 AI 优化");
        return (int)ctx->response->status_code;
    }
    std::string kindHint = ideAiTrim(reqStr(req, "kind", "agent"));
    if (current.is_object() && current.contains("kind") && current["kind"].is_string()) {
        std::string sk = ideAiTrim(current["kind"].get<std::string>());
        if (!sk.empty()) kindHint = sk;
    }
    if (!pluginrepo::validKind(kindHint)) kindHint = "agent";
    if (intent.empty()) {
        if (stage == "verify")
            intent = "审查当前实现的完整性、安全性与界面一致性，只报告问题";
        else if (stage == "develop")
            intent = "按需求实现完整源码，替换所有占位与未实现逻辑";
        else
            intent = "检查当前方案，补齐缺失内容并修正不一致；保持原有意图与已填对的字段。";
    }
    json target = collectIdeTarget(req, false);
    std::string error_text = clampText(ideAiTrim(reqStr(req, "error")), 8000);
    long long project_id = reqInt(req, "project_id", 0);
    std::string tgt_devid = target.is_object() ? ideAiTrim(js(target, "devid")) : std::string();
    std::string tgt_agent = target.is_object() ? ideAiTrim(js(target, "agent")) : std::string();
    if (!tgt_devid.empty() && tgt_agent.empty()) {
        apiBad(ctx, "请选择设备上的编程 Agent 类型（agent）");
        return (int)ctx->response->status_code;
    }
    if (tgt_devid.empty()) {
        AiProfile pre = loadAiProfile(*d.db, d.cfg ? d.cfg->db_path : std::string(), aiSubject(snap));
        if (!pre.ready()) {
            std::string miss = pre.missing();
            apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE,
                     miss.empty() ? "AI 未配置：请先在模型设置里配置服务商" : miss);
            return (int)ctx->response->status_code;
        }
    }

    pluginideai::Input in;
    in.actor = snap;
    in.actor_label = actor_label;
    in.target = target;
    in.stage = stage;
    in.mode = mode;
    in.intent = intent;
    in.error = error_text;
    in.kind_hint = kindHint;
    in.current = current;
    in.plugin_id = current.contains("plugin") && current["plugin"].is_object()
                       ? js(current["plugin"], "id")
                       : std::string();
    in.project_id = project_id;

    if (!d.spawn([d, ctx, in, actor_label, mode, stage, kindHint, target, project_id]() {
            pluginideai::Output out;
            auto t0 = std::chrono::steady_clock::now();
            bool ok = pluginideai::call(d, in, out);
            (void)t0;
            std::string devid = target.is_object() ? js(target, "devid") : std::string();
            std::string agent = target.is_object() ? js(target, "agent") : std::string();
            std::string detail = "stage=" + stage + " mode=" + mode + " model=" + out.model +
                                 (devid.empty() ? std::string() : " devid=" + devid) +
                                 (agent.empty() ? std::string() : " agent=" + agent);
            if (!ok) {
                std::string err = out.error.empty() ? std::string("AI 生成失败") : out.error;
                bool validation = err.find("未通过校验") != std::string::npos ||
                                  err.find("校验") != std::string::npos;
                int status = validation ? HTTP_STATUS_UNPROCESSABLE_ENTITY : HTTP_STATUS_BAD_GATEWAY;
                json resp;
                resp["error"] = err;
                sendIfRunning(d, ctx, status, resp.dump());
                aiAudit(*d.audit, "ai:assistant|" + actor_label, "plugin.ide.ai", "plugin", "-",
                        "error", clampText(detail + " error=" + err, 250), "");
                return;
            }
            json data;
            data["mode"] = mode;
            data["stage"] = stage;
            data["summary"] = out.summary;
            data["notes"] = out.notes;
            data["prompt_id"] = out.prompt_id;
            data["prompt_version"] = out.prompt_version;
            if (stage == "verify") {
                data["issues"] = out.issues;
            } else {
                data["spec"] = out.spec;
                data["analysis"] = out.analysis;
            }
            json resp;
            resp["ok"] = true;
            resp["data"] = data;
            resp["model"] = out.model;
            sendIfRunning(d, ctx, resp.dump());
            std::string pid = out.spec.is_object() && out.spec.contains("plugin") &&
                                      out.spec["plugin"].is_object()
                                  ? js(out.spec, "kind") + "/" + js(out.spec["plugin"], "id")
                                  : std::string("-");
            aiAudit(*d.audit, "ai:assistant|" + actor_label, "plugin.ide.ai", "plugin", pid, "ok",
                    detail, "");
        })) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, "后台作业繁忙，请稍后再试");
        return (int)ctx->response->status_code;
    }
    return HTTP_STATUS_NEXT;
}

void handleIdeTargets(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    std::vector<DeviceBrief> briefs;
    if (d.relay) {
        callRelayVia(d, [&]() {
            briefs = d.relay->deviceBriefs();
            return std::string("1");
        });
    }
    std::vector<DeviceMeta> metas;
    if (d.db) d.db->resDevicesMetaList(metas);
    std::map<std::string, std::string> name_of;
    std::map<std::string, std::string> ver_of;
    for (const auto& m : metas) {
        name_of[m.devid] = m.name;
        ver_of[m.devid] = m.version;
    }
    json devices = json::array();
    std::set<std::string> seen;
    for (const auto& b : briefs) {
        if (!actorOwnsDevidIde(d, actor, b.devid)) continue;
        seen.insert(b.devid);
        devices.push_back(json{{"devid", b.devid}, {"name", name_of[b.devid]},
                               {"online", true}, {"version", b.version}});
    }
    for (const auto& m : metas) {
        if (seen.count(m.devid)) continue;
        if (!actorOwnsDevidIde(d, actor, m.devid)) continue;
        devices.push_back(json{{"devid", m.devid}, {"name", m.name}, {"online", false},
                               {"version", m.version}});
    }
    std::string devid = ctx->param("devid");
    json agents = json::array();
    std::string probe_error;
    std::string default_agent;
    if (!devid.empty()) {
        if (!actorOwnsDevidIde(d, actor, devid)) {
            probe_error = "设备不在授权范围内";
        } else {
            json out;
            std::string perr;
            if (!aiAgentPluginCall(d, actor, devid, "coding-agent", "probe", false, json::object(),
                                   20000, out, perr)) {
                probe_error = perr.empty() ? std::string("探测设备编程 Agent 失败") : perr;
            } else {
                default_agent = js(out, "default_agent");
                if (out.contains("items") && out["items"].is_array()) {
                    for (const auto& it : out["items"]) {
                        if (!it.is_object()) continue;
                        json models = json::array();
                        if (it.contains("models") && it["models"].is_array()) models = it["models"];
                        json permissions = json::array();
                        if (it.contains("permissions") && it["permissions"].is_array()) permissions = it["permissions"];
                        json modes = json::array();
                        if (it.contains("modes") && it["modes"].is_array()) modes = it["modes"];
                        agents.push_back(json{
                            {"agent", js(it, "agent")},
                            {"available", jb(it, "available", false)},
                            {"version", js(it, "version")},
                            {"installed_version", js(it, "installed_version")},
                            {"managed", jb(it, "managed", false)},
                            {"command", js(it, "command")},
                            {"resolved", js(it, "resolved")},
                            {"model", js(it, "model")},
                            {"models", models},
                            {"modes", modes},
                            {"permissions", permissions},
                            {"default", jb(it, "default", false)},
                            {"install_package", js(it, "install_package")}});
                    }
                }
            }
        }
    }
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"devices", devices},
                                    {"devid", devid},
                                    {"agents", agents},
                                    {"default_agent", default_agent},
                                    {"probe_error", probe_error}}}});
}

const char* kIdeTargetPrefKey = "plugin_ide_target";

json ideTargetFromPref(const std::string& raw) {
    json out = json{{"devid", ""}, {"agent", ""}, {"model", ""}, {"mode", ""}, {"permission_mode", ""}};
    if (raw.empty()) return out;
    json p = json::parse(raw, nullptr, false);
    if (!p.is_object()) return out;
    out["devid"] = p.contains("devid") && p["devid"].is_string() ? p["devid"].get<std::string>() : "";
    out["agent"] = p.contains("agent") && p["agent"].is_string() ? p["agent"].get<std::string>() : "";
    out["model"] = p.contains("model") && p["model"].is_string() ? p["model"].get<std::string>() : "";
    out["mode"] = p.contains("mode") && p["mode"].is_string() ? p["mode"].get<std::string>() : "";
    out["permission_mode"] = p.contains("permission_mode") && p["permission_mode"].is_string()
                                 ? p["permission_mode"].get<std::string>() : "";
    // 旧版账号偏好里 mode 存的是权限：自动迁移到 permission_mode，工作模式回默认。
    migrateIdeTargetModes(out);
    return out;
}

void handleIdeTargetGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    json data = json{{"devid", ""}, {"agent", ""}, {"model", ""}, {"mode", ""}, {"permission_mode", ""}};
    if (d.db) {
        std::map<std::string, std::string> prefs;
        if (d.db->getUserPrefs(actor.id, prefs)) {
            auto it = prefs.find(kIdeTargetPrefKey);
            if (it != prefs.end()) data = ideTargetFromPref(it->second);
        }
    }
    apiJson(ctx, json{{"ok", true}, {"data", data}});
}

void handleIdeTargetSet(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    json req = reqBodyObj(ctx);
    std::string devid = ideAiTrim(reqStr(req, "devid"));
    std::string agent = ideAiTrim(reqStr(req, "agent"));
    std::string model = ideAiTrim(reqStr(req, "model"));
    std::string mode = ideAiTrim(reqStr(req, "mode"));
    std::string permission_mode = ideAiTrim(reqStr(req, "permission_mode"));
    if (devid.size() > 128 || agent.size() > 64 || model.size() > 128 || mode.size() > 64 ||
        permission_mode.size() > 64) {
        apiBad(ctx, "目标配置字段过长");
        return;
    }
    if (!devid.empty() && (!actorOwnsDevidIde(d, actor, devid) || !ideDeviceKnown(d, devid))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "设备不在授权范围内");
        return;
    }
    if (devid.empty()) {
        agent.clear();
        model.clear();
        mode.clear();
        permission_mode.clear();
    }
    json data = json{{"devid", devid}, {"agent", agent}, {"model", model}, {"mode", mode},
                     {"permission_mode", permission_mode}};
    migrateIdeTargetModes(data);
    mode = data["mode"].get<std::string>();
    permission_mode = data["permission_mode"].get<std::string>();
    if (d.db == nullptr || !d.db->setUserPref(actor.id, kIdeTargetPrefKey, data.dump())) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "保存目标配置失败");
        return;
    }
    writeAudit(d, actor.username, "plugin.ide.target",
               devid.empty() ? "clear" : devid + " agent=" + agent + " model=" + model + " mode=" + mode +
                   " permission_mode=" + permission_mode);
    apiJson(ctx, json{{"ok", true}, {"data", data}});
}

void handlePromptsList(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    pluginideprompt::seedIfEmpty(*d.db, a.username.empty() ? "system" : a.username);
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::string out;
    if (!d.db->pluginIdePromptList(ctx->param("stage"), ctx->param("status"), page, page_size,
                                   out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询提示词列表失败");
        return;
    }
    json j = json::parse(out, nullptr, false);
    if (!j.is_object()) j = json::object();
    json stages = json::array();
    for (const auto& s : pluginideprompt::stages())
        stages.push_back(json{{"key", s}, {"description", pluginideprompt::stageDescription(s)}});
    j["stages"] = stages;
    apiJson(ctx, json{{"ok", true}, {"data", j}});
}

void handlePromptCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    json req = reqBodyObj(ctx);
    std::string stage = ideAiTrim(reqStr(req, "stage"));
    if (!promptStageValid(stage)) {
        apiBad(ctx, "stage 不合法");
        return;
    }
    std::string content = reqStr(req, "content");
    if (content.empty()) {
        apiBad(ctx, "content 不能为空");
        return;
    }
    if (content.size() > 64 * 1024) {
        apiBad(ctx, "提示词内容超过 64KB");
        return;
    }
    std::string name = ideAiTrim(reqStr(req, "name"));
    if (name.empty()) name = stage;
    std::string description = clampText(ideAiTrim(reqStr(req, "description")), 500);
    std::string vars = "[]", tags = "[]";
    if (req.contains("variables") && req["variables"].is_array()) vars = req["variables"].dump();
    if (req.contains("tags") && req["tags"].is_array()) tags = req["tags"].dump();
    std::string source = ideAiTrim(reqStr(req, "source", "user"));
    if (source != "user" && source != "ai") source = "user";
    long long parent_id = reqInt(req, "parent_id", 0);
    std::string status = ideAiTrim(reqStr(req, "status", "draft"));
    if (reqBool(req, "activate", false)) status = "active";
    if (status != "active" && status != "draft" && status != "archived") {
        apiBad(ctx, "status 只能是 active/draft/archived");
        return;
    }
    long long id = 0;
    std::string err;
    if (!d.db->pluginIdePromptCreate(stage, name, content, description, vars, tags, source,
                                     parent_id, status, a.username, id, err)) {
        apiBad(ctx, err.empty() ? "创建提示词失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.prompt.create",
               "id=" + std::to_string(id) + " stage=" + stage + " name=" + name +
                   " status=" + status);
    std::string out;
    bool found = false;
    d.db->pluginIdePromptGet(id, out, found);
    json item = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", item.is_object() ? item : json::object()}});
}

void handlePromptPatch(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiNotFound(ctx, "提示词不存在");
        return;
    }
    json req = reqBodyObj(ctx);
    bool set_content = req.contains("content");
    std::string content = set_content ? reqStr(req, "content") : std::string();
    bool set_name = req.contains("name");
    std::string name = set_name ? ideAiTrim(reqStr(req, "name")) : std::string();
    bool set_desc = req.contains("description");
    std::string desc = set_desc ? clampText(ideAiTrim(reqStr(req, "description")), 500)
                                : std::string();
    bool set_status = req.contains("status");
    std::string status = set_status ? ideAiTrim(reqStr(req, "status")) : std::string();
    std::string err;
    if (!d.db->pluginIdePromptUpdate(id, set_content, content, set_name, name, set_desc, desc,
                                     set_status, status, err)) {
        if (err == "提示词不存在") apiNotFound(ctx, err);
        else apiBad(ctx, err.empty() ? "更新提示词失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.prompt.update",
               "id=" + std::to_string(id) + (set_status ? " status=" + status : "") +
                   (set_content ? " content_updated=1" : ""));
    std::string out;
    bool found = false;
    d.db->pluginIdePromptGet(id, out, found);
    json item = json::parse(out, nullptr, false);
    if (!found) {
        apiNotFound(ctx, "提示词不存在");
        return;
    }
    apiJson(ctx, json{{"ok", true}, {"data", item}});
}

void handlePromptActivate(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiNotFound(ctx, "提示词不存在");
        return;
    }
    std::string stage, err;
    if (!d.db->pluginIdePromptActivate(id, stage, err)) {
        if (err == "提示词不存在") apiNotFound(ctx, err);
        else apiBad(ctx, err.empty() ? "激活提示词失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.prompt.activate",
               "id=" + std::to_string(id) + " stage=" + stage);
    std::string out;
    bool found = false;
    d.db->pluginIdePromptGet(id, out, found);
    json item = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", item.is_object() ? item : json::object()}});
}

void handlePromptEvaluationReport(const AdminDeps&, const HttpContextPtr& ctx) {
    apiError(ctx, HTTP_STATUS_GONE, "评测报告由 Relay 内部 runner 自动生成，不能手工提交");
}

void handlePromptEvaluations(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long prompt_id = atoll(ctx->param("id").c_str());
    if (prompt_id <= 0) {
        apiNotFound(ctx, "提示词不存在");
        return;
    }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    std::string out;
    if (!d.db->pluginIdePromptEvaluations(prompt_id, page, page_size, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询提示词评测报告失败");
        return;
    }
    json data = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", data.is_object() ? data : json::object()}});
}

void handlePromptDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiNotFound(ctx, "提示词不存在");
        return;
    }
    std::string err;
    if (!d.db->pluginIdePromptDelete(id, err)) {
        if (err == "提示词不存在") apiNotFound(ctx, err);
        else apiBad(ctx, err.empty() ? "删除提示词失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.prompt.delete", "id=" + std::to_string(id));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"id", id}}}});
}

void handlePromptRuns(const AdminDeps& d, const HttpContextPtr& ctx) {
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    long long project_id = atoll(ctx->param("project_id").c_str());
    std::string out;
    if (!d.db->pluginIdePromptRuns(ctx->param("stage"), project_id, page, page_size, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询运行记录失败");
        return;
    }
    json j = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", j.is_object() ? j : json::object()}});
}

int handlePromptIterate(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (!hasPermIn(d, "ai.chat")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 ai.chat 权限才能提炼提示词");
        return (int)ctx->response->status_code;
    }
    AdminActor snap = currentActorSnapshot();
    std::string actor_label = currentActorLabel();
    if (actor_label.empty()) actor_label = "anonymous";
    json req = reqBodyObj(ctx);
    std::string stage = ideAiTrim(reqStr(req, "stage"));
    if (!promptStageValid(stage)) {
        apiBad(ctx, "stage 不合法");
        return (int)ctx->response->status_code;
    }
    std::string guidance = clampText(ideAiTrim(reqStr(req, "guidance")), 2000);
    bool activate = reqBool(req, "activate", false);
    int count = (int)reqInt(req, "count", 5);
    if (count < 1) count = 1;
    if (count > 20) count = 20;
    long long project_id = reqInt(req, "project_id", 0);
    json target = collectIdeTarget(req);

    if (!d.spawn([d, ctx, snap, actor_label, stage, guidance, activate, count, project_id,
                  target]() {
            pluginideprompt::ActivePrompt cur, iter;
            std::string perr;
            if (!pluginideprompt::activePrompt(*d.db, stage, snap.username, cur, perr)) {
                json resp{{"error", perr.empty() ? std::string("读取当前提示词失败") : perr}};
                sendIfRunning(d, ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, resp.dump());
                return;
            }
            if (!pluginideprompt::activePrompt(*d.db, "iterate", snap.username, iter, perr)) {
                json resp{{"error", perr.empty() ? std::string("读取 iterate 提示词失败") : perr}};
                sendIfRunning(d, ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, resp.dump());
                return;
            }
            std::string cur_json;
            bool cur_found = false;
            d.db->pluginIdePromptGet(cur.id, cur_json, cur_found);
            json cur_item = json::parse(cur_json, nullptr, false);
            if (!cur_item.is_object()) cur_item = json::object();
            std::string runs_json;
            d.db->pluginIdePromptRuns(stage, project_id, 1, count, runs_json);
            json runs = json::parse(runs_json, nullptr, false);
            json payload;
            payload["stage"] = stage;
            payload["current_prompt"] = json{{"id", cur.id}, {"name", cur.name},
                                             {"version", cur.version}, {"content", cur.content}};
            payload["stats"] = json{{"use_count", cur_item.value("use_count", 0LL)},
                                    {"success_count", cur_item.value("success_count", 0LL)},
                                    {"fail_count", cur_item.value("fail_count", 0LL)},
                                    {"avg_ms", cur_item.value("avg_ms", 0LL)}};
            payload["recent_runs"] =
                runs.is_object() && runs.contains("items") && runs["items"].is_array()
                    ? runs["items"]
                    : json::array();
            payload["guidance"] = guidance;
            payload["project_id"] = project_id;
            std::string sys = iter.content;
            if (sys.empty()) sys = pluginideprompt::builtinPrompt("iterate");
            sys = pluginideprompt::render(
                sys, {{"stage", stage}, {"intent", guidance}, {"error", ""}, {"kind", ""},
                      {"plugin_id", ""}});
            json doc;
            std::string content, model_used, devid, agent, err;
            long long pid = 0;
            int pver = 0;
            auto iter_t0 = std::chrono::steady_clock::now();
            bool ok = pluginideai::callRaw(d, snap, actor_label, target, "iterate", payload, sys,
                                           ideAiDump(payload), 4096, doc, content, model_used,
                                           pid, pver, devid, agent, err);
            long long iter_ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - iter_t0)
                                    .count();
            if (!ok) {
                long long run_id = 0;
                std::string rerr;
                d.db->pluginIdePromptRecordRun(iter.id, "iterate", project_id, devid, agent,
                                               model_used, false, err, iter_ms, "stage=" + stage,
                                               snap.username, run_id, rerr);
                writeAudit(d, snap.username, "plugin.ide.prompt.iterate",
                           "stage=" + stage + " ok=0 error=" + clampText(err, 180));
                json resp{{"error", err.empty() ? std::string("AI 提炼失败") : err}};
                sendIfRunning(d, ctx, HTTP_STATUS_BAD_GATEWAY, resp.dump());
                return;
            }
            json parsed = parseIdeJson(content);
            std::string new_content = js(parsed, "content");
            std::string summary = clampText(ideAiTrim(js(parsed, "summary")), 240);
            if (new_content.empty()) {
                long long run_id = 0;
                std::string rerr;
                d.db->pluginIdePromptRecordRun(iter.id, "iterate", project_id, devid, agent,
                                               model_used, false, "AI 输出缺少 content", iter_ms,
                                               "stage=" + stage, snap.username, run_id, rerr);
                writeAudit(d, snap.username, "plugin.ide.prompt.iterate",
                           "stage=" + stage + " ok=0 error=missing content");
                json resp{{"error", "AI 返回的提示词格式不正确（缺少 content）"}};
                sendIfRunning(d, ctx, HTTP_STATUS_UNPROCESSABLE_ENTITY, resp.dump());
                return;
            }
            if (new_content.size() > 64 * 1024) {
                new_content = new_content.substr(0, 64 * 1024);
            }
            std::string vars = "[]", tags = "[]";
            if (cur_item.contains("variables") && cur_item["variables"].is_array())
                vars = cur_item["variables"].dump();
            if (cur_item.contains("tags") && cur_item["tags"].is_array())
                tags = cur_item["tags"].dump();
            std::string pname = cur.name.empty() ? stage : cur.name;
            long long new_id = 0;
            std::string cerr;
            std::string new_status = activate ? "active" : "draft";
            if (!d.db->pluginIdePromptCreate(stage, pname, new_content, summary, vars, tags, "ai",
                                             cur.id, new_status, snap.username, new_id, cerr)) {
                writeAudit(d, snap.username, "plugin.ide.prompt.iterate",
                           "stage=" + stage + " ok=0 error=" + clampText(cerr, 180));
                json resp{{"error", cerr.empty() ? std::string("保存新提示词失败") : cerr}};
                sendIfRunning(d, ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, resp.dump());
                return;
            }
            long long run_id = 0;
            std::string rerr;
            d.db->pluginIdePromptRecordRun(iter.id, "iterate", project_id, devid, agent, model_used,
                                           true, "", iter_ms, "stage=" + stage + " -> v" +
                                                             std::to_string(cur.version + 1),
                                           snap.username, run_id, rerr);
            writeAudit(d, snap.username, "plugin.ide.prompt.iterate",
                       "stage=" + stage + " base=c" + std::to_string(cur.id) + "@v" +
                           std::to_string(cur.version) + " new=" + std::to_string(new_id) +
                           " status=" + new_status + " summary=" + clampText(summary, 120));
            std::string out;
            bool found = false;
            d.db->pluginIdePromptGet(new_id, out, found);
            json item = json::parse(out, nullptr, false);
            json resp;
            resp["ok"] = true;
            resp["data"] = json{{"prompt", item.is_object() ? item : json::object()},
                                {"previous_version", cur.version},
                                {"new_version", cur.version + 1},
                                {"summary", summary},
                                {"activated", activate},
                                {"model", model_used}};
            sendIfRunning(d, ctx, resp.dump());
        })) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, "后台作业繁忙，请稍后再试");
        return (int)ctx->response->status_code;
    }
    return HTTP_STATUS_NEXT;
}

void handleIdeVerify(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    json raw = req.contains("spec") && req["spec"].is_object() ? req["spec"] : req;
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, err.empty() ? "spec 校验失败" : err);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    json issues;
    bool ok = false;
    pluginide::verifySpec(spec, analysis, files, issues, ok);
    json data;
    data["ok"] = ok;
    data["issues"] = issues;
    data["files"] = (int)files.size();
    if (reqBool(req, "compile", false)) {
        std::string source = spec.contains("source") && spec["source"].is_string()
                                 ? spec["source"].get<std::string>()
                                 : std::string();
        if (source.empty()) {
            issues.push_back(json{{"severity", "error"}, {"message", "源码为空，无法编译"}});
            ok = false;
        } else {
            std::string arch;
            std::string aerr;
            if (!pluginidecompile::resolveArch(reqStr(req, "arch"),
                                               js(spec["plugin"], "arch", "all"), arch, aerr)) {
                issues.push_back(json{{"severity", "error"}, {"message", aerr}});
                ok = false;
                data["compile"] = json{{"ok", false}, {"error", aerr}};
            } else {
                pluginidecompile::Result res;
                std::string cerr;
                bool cok = pluginidecompile::compileAndSave(spec, source, arch, "", 0, res, cerr);
                data["compile"] = json{{"ok", cok},
                                       {"arch", arch},
                                       {"size", res.size},
                                       {"sha256", res.sha256},
                                       {"elapsed_ms", res.elapsed_ms},
                                       {"error", cok ? std::string() : cerr},
                                       {"output", res.output}};
                if (!cok) {
                    issues.push_back(json{{"severity", "error"},
                                          {"message", "编译失败: " + clampText(cerr, 800)}});
                    ok = false;
                }
            }
        }
    }
    data["ok"] = ok;
    data["issues"] = issues;
    data["analysis"] = analysis;
    apiJson(ctx, json{{"ok", true}, {"data", data}});
}

void handleProjectCompile(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权访问该项目");
        return;
    }
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json raw = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, "项目 spec 校验失败: " + err);
        return;
    }
    std::string source = spec.contains("source") && spec["source"].is_string()
                             ? spec["source"].get<std::string>()
                             : std::string();
    if (source.empty()) {
        apiBad(ctx, "源码为空，请先实现插件源码");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string arch, aerr;
    if (!pluginidecompile::resolveArch(reqStr(req, "arch"), js(spec["plugin"], "arch", "all"),
                                       arch, aerr)) {
        apiBad(ctx, aerr);
        return;
    }
    pluginidecompile::Result res;
    std::string cerr;
    bool ok = pluginidecompile::compileAndSave(spec, source, arch, stateDirForIde(d), id, res, cerr);
    writeAudit(d, a.username, "plugin.ide.compile",
               "id=" + std::to_string(id) + " plugin=" + js(spec, "kind") + "/" +
                   js(spec["plugin"], "id") + " arch=" + arch + (ok ? " ok=1" : " ok=0") +
                   (ok ? "" : " error=" + clampText(cerr, 160)));
    recordIdeEvent(d, id, a.username, "backend", "project.compile", ok ? "编译插件动态库" : "编译失败",
                   3,
                   json{{"ok", ok}, {"arch", arch}, {"size", res.size}, {"sha256", res.sha256},
                        {"path", res.path}, {"elapsed_ms", res.elapsed_ms},
                        {"error", ok ? std::string() : cerr}},
                   json());
    if (!ok) {
        apiError(ctx, HTTP_STATUS_UNPROCESSABLE_ENTITY, cerr.empty() ? "编译失败" : cerr);
        return;
    }
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"ok", true},
                                    {"arch", res.arch},
                                    {"size", res.size},
                                    {"sha256", res.sha256},
                                    {"path", res.path},
                                    {"elapsed_ms", res.elapsed_ms},
                                    {"output", res.output}}}});
}

void handleProjectPublish(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权发布该项目");
        return;
    }
    if (jb(p, "evaluation")) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "只读盲测项目不能发布");
        return;
    }
    if (!actorPermAllowed(a, "plugin.write") && !actorPermAllowed(a, "plugin.publish")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "缺少 plugin.publish / plugin.write 权限");
        return;
    }
    std::string latest_jobs;
    if (!d.db->pluginIdeJobList(id, 1, 1, latest_jobs)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "检查项目最新任务失败");
        return;
    }
    const auto jobs = json::parse(latest_jobs).at("items");
    if (!jobs.empty() && js(jobs.front(), "status") == "needs_confirmation") {
        apiError(ctx, HTTP_STATUS_CONFLICT, "请先补充当前任务的需求");
        return;
    }
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json raw = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, "项目 spec 校验失败: " + err);
        return;
    }
    std::string source = spec.contains("source") && spec["source"].is_string()
                             ? spec["source"].get<std::string>()
                             : std::string();
    if (source.empty()) {
        apiBad(ctx, "源码为空，请先实现插件源码");
        return;
    }
    json req = reqBodyObj(ctx);
    json publish_opts{{"auto_publish", true}, {"publish", true},
                      {"publisher", reqStr(req, "publisher")}, {"changelog", reqStr(req, "changelog")}};
    json publish_state;
    if (!pluginidepipeline::prepareAutoPublishVersion(d, a, id, publish_state, spec, publish_opts, err)) {
        apiBad(ctx, "发布前准备失败: " + err);
        return;
    }
    source = spec.contains("source") && spec["source"].is_string()
                 ? spec["source"].get<std::string>() : std::string();
    if (source.empty()) {
        apiBad(ctx, "源码为空，请先实现插件源码");
        return;
    }
    analysis = json::object();
    json renorm;
    if (!pluginide::normalizeSpec(spec, tax, renorm, analysis, err)) {
        apiBad(ctx, "发布前 spec 校验失败: " + err);
        return;
    }
    spec = std::move(renorm);
    std::string arch, aerr;
    if (!pluginidecompile::resolveArch(reqStr(req, "arch"), js(spec["plugin"], "arch", "all"),
                                       arch, aerr)) {
        apiBad(ctx, aerr);
        return;
    }
    pluginidecompile::Result res;
    std::string cerr;
    if (!pluginidecompile::compileAndSave(spec, source, arch, stateDirForIde(d), id, res, cerr)) {
        recordIdeEvent(d, id, a.username, "backend", "project.publish", "发布前编译失败", 4,
                       json{{"ok", false}, {"error", cerr}}, json());
        apiBad(ctx, "发布前编译失败: " + cerr);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    std::string kind = js(spec, "kind", "agent");
    std::string plugin_id = js(spec["plugin"], "id");
    std::string version = js(spec["plugin"], "version", "0.1.0");
    std::string readme;
    {
        std::string target = "plugins/" + kind + "/" + plugin_id + "/README.md";
        for (const auto& f : files) {
            if (f.path.size() > target.size() &&
                f.path.compare(f.path.size() - target.size(), target.size(), target) == 0) {
                readme = f.content;
                break;
            }
            if (readme.empty() && f.path.size() > 9 &&
                f.path.compare(f.path.size() - 9, 9, "README.md") == 0)
                readme = f.content;
        }
    }
    json mf = spec["plugin"];
    mf["schema"] = 2;
    if (req.contains("publisher") && req["publisher"].is_string() &&
        !req["publisher"].get<std::string>().empty())
        mf["publisher"] = req["publisher"];
    if (req.contains("changelog") && req["changelog"].is_string() &&
        !req["changelog"].get<std::string>().empty())
        mf["changelog"] = req["changelog"];
    if (!mf.contains("changelog") || !mf["changelog"].is_string() ||
        mf["changelog"].get<std::string>().empty())
        mf["changelog"] = "首个版本：由插件 IDE 编译发布";
    std::string incoming_rel = "plugins/_incoming/" + kind + "/" + AdminDb::randomHex(8);
    std::string incoming_abs;
    if (!d.cfg || d.cfg->file_dir.empty() ||
        !adminRepoPath(d.cfg->file_dir, incoming_rel, incoming_abs) ||
        !rtfs::mkdirs(incoming_abs, 0700)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "无法创建发布暂存目录");
        return;
    }
    {
        FILE* fp = fopen((incoming_abs + "/lib" + plugin_id + ".so").c_str(), "wb");
        if (!fp || (res.so.size() && fwrite(res.so.data(), 1, res.so.size(), fp) != res.so.size()) ||
            fclose(fp) != 0) {
            if (fp) fclose(fp);
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "写入发布包失败");
            return;
        }
    }
    json creq;
    creq["kind"] = kind;
    creq["id"] = plugin_id;
    creq["version"] = version;
    creq["arch"] = arch;
    creq["dir"] = incoming_rel;
    creq["name"] = "lib" + plugin_id + ".so";
    creq["label"] = js(spec["plugin"], "name", plugin_id);
    creq["description"] = js(spec["plugin"], "description");
    creq["changelog"] = mf["changelog"];
    creq["doc"] = readme;
    creq["meta"] = mf;
    json cresp;
    int cstatus = 200;
    std::string cerr2;
    bool cok = pluginpublish::commitCore(d, a, creq, cresp, cstatus, cerr2, id);
    if (!cok) {
        std::string msg = cerr2;
        if (cresp.is_object() && cresp.contains("error") && cresp["error"].is_string())
            msg = cresp["error"].get<std::string>();
        recordIdeEvent(d, id, a.username, "backend", "project.publish", "发布失败", 4,
                       json{{"ok", false}, {"version", version}, {"arch", arch}, {"error", msg}},
                       json());
        writeAudit(d, a.username, "plugin.ide.publish",
                   "id=" + std::to_string(id) + " ok=0 error=" + clampText(msg, 160));
        apiError(ctx, cstatus == 200 ? HTTP_STATUS_BAD_REQUEST : cstatus,
                 msg.empty() ? "发布失败" : msg);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.publish",
               "id=" + std::to_string(id) + " plugin=" + kind + "/" + plugin_id + " " + version +
                   " " + arch + " state=" + js(cresp, "state"));
    recordIdeEvent(d, id, a.username, "backend", "project.publish", "发布插件到仓库", 4,
                   json{{"ok", true}, {"state", js(cresp, "state")}, {"version", version},
                        {"arch", arch}, {"plugin_id", plugin_id}},
                   json());
    apiJson(ctx, cresp);
}

void handleProjectDeploy(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权部署该项目");
        return;
    }
    if (jb(p, "evaluation")) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "只读盲测项目不能部署");
        return;
    }
    if (!actorPermAllowed(a, "plugin.write")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "缺少 plugin.write 权限");
        return;
    }
    const auto meta = p.value("spec", json::object()).value("plugin", json::object());
    const auto kind = js(p, "kind", "agent");
    const json req = reqBodyObj(ctx);
    const std::string version = reqStr(req, "version", js(meta, "version"));
    if (!pluginrepo::validVersion(version)) {
        apiBad(ctx, "version 不合法");
        return;
    }
    const json devids = req.value("devids", req.value("deploy_devids", json::array()));
    std::string requested_arch = reqStr(req, "arch");
    if (kind == "agent") {
        if (!devids.is_array() || devids.empty()) {
            apiBad(ctx, "devids 不能为空");
            return;
        }
        for (const auto& device : devids) {
            if (!device.is_string() || !ownsDevidIn(d, device.get<std::string>())) {
                apiError(ctx, HTTP_STATUS_FORBIDDEN, "部署设备不在授权范围内");
                return;
            }
        }
        if ((requested_arch.empty() || requested_arch == "all") && d.relay) {
            const std::string device = devids.front().get<std::string>();
            requested_arch = callRelayVia(d, [d, device]() { return d.relay->agentArch(device.c_str()); });
        }
    }
    std::string arch, err;
    if (!pluginidecompile::resolveArch(requested_arch, js(meta, "arch", "all"), arch, err)) {
        apiBad(ctx, err);
        return;
    }
    const json opts{{"arch", arch}, {"deploy_version", version}, {"deploy_devids", devids},
                    {"wait_deploy", reqBool(req, "wait_deploy", true)}};
    const std::vector<std::string> stages{"deploy"};
    long long job_id = 0;
    if (!pluginidepipeline::start(d, a, currentActorLabel(), id, opts, "", stages, opts, job_id, err)) {
        if (err == "项目有进行中的开发任务" || err == "盲测项目不允许再次开发" || err == "请先补充当前任务的需求")
            apiError(ctx, HTTP_STATUS_CONFLICT, err);
        else if (err == "项目不存在") apiNotFound(ctx, err);
        else apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "创建部署验证作业失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.deploy",
               "id=" + std::to_string(id) + " job=" + std::to_string(job_id) + " " + kind + "/" +
                   js(meta, "id") + " " + version + " " + arch);
    apiJson(ctx, json{{"ok", true}, {"data", json{{"job_id", job_id}, {"stages", stages}}}});
}

void handlePipelineStart(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    std::string actor_label = currentActorLabel();
    if (actor_label.empty()) actor_label = a.username;
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权操作该项目");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string intent = clampText(ideAiTrim(reqStr(req, "intent")), 4000);
    const long long confirmation_id = reqInt(req, "confirmation_job_id", 0);
    json confirmation_target, clarification_context;
    std::vector<std::string> stages;
    std::string serr;
    if (req.contains("confirmation_job_id")) {
        if (confirmation_id <= 0 || intent.empty() || req.contains("feedback") || reqBool(req, "revise", false)) {
            apiBad(ctx, "请在原项目中补充本次需求，不能同时发起续开发或反馈迭代");
            return;
        }
        bool found_job = false;
        std::string raw;
        if (!d.db->pluginIdeJobGet(confirmation_id, raw, found_job)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取待确认任务失败");
            return;
        }
        const auto prior = found_job ? json::parse(raw, nullptr, false) : json();
        if (!prior.is_object() || reqInt(prior, "project_id", 0) != id ||
            reqInt(prior, "owner_user_id", 0) != a.id || js(prior, "status") != "needs_confirmation") {
            apiError(ctx, HTTP_STATUS_CONFLICT, "待确认任务不属于当前项目和账号，或已失效");
            return;
        }
        confirmation_target = prior.at("target");
        const auto& result = prior.at("result");
        const auto& detail = result.at("stages").back().at("detail");
        stages = result.at("planned_stages").get<std::vector<std::string>>();
        clarification_context = confirmation_target.value("clarification_context", json::object());
        if (!clarification_context.contains("original_intent")) clarification_context["original_intent"] = js(prior, "intent");
        auto& turns = clarification_context["turns"];
        if (turns.is_null()) turns = json::array();
        turns.push_back(json{{"question", js(detail, "clarification")}, {"answer", intent}});
        if (turns.size() > 4) turns.erase(turns.begin());
        if (detail.contains("conversation_vision"))
            clarification_context["previous_vision"] = detail.at("conversation_vision");
    } else if (!pluginidepipeline::resolveStages(req, js(p, "kind", "agent"), js(p, "plugin_id"), stages,
                                                 serr)) {
        apiBad(ctx, serr.empty() ? "流水线阶段不合法" : serr);
        return;
    }
    const bool revise = reqBool(req, "revise", false);
    if (revise && (intent.empty() || !p.contains("spec") || js(p["spec"], "source").empty())) {
        apiBad(ctx, "续开发需要已保存的源码和本次修改需求");
        return;
    }
    long long conversation_message_id = 0;
    if (req.contains("conversation_message_id")) {
        conversation_message_id = reqInt(req, "conversation_message_id", 0);
        std::vector<AdminDb::ReviewImage> attachments;
        if (req.contains("feedback") || conversation_message_id <= 0 ||
            !d.db->pluginIdeMessageImages(id, conversation_message_id, a.id, "ui", false, attachments)) {
            apiBad(ctx, "会话消息不属于当前项目和账号，或不能用于发起开发");
            return;
        }
        if (!attachments.empty()) {
            const auto profile = loadAiProfile(*d.db, d.cfg->db_path, aiSubject(a));
            if (!profile.ready() || profile.is_agent || profile.is_cli) {
                apiBad(ctx, "会话截图需要在 AI 模型配置中选择支持图片的 HTTP 模型");
                return;
            }
        }
    }
    json feedback;
    long long feedback_message_id = 0;
    if (req.contains("feedback")) {
        if (!revise || !req["feedback"].is_object()) {
            apiBad(ctx, "只有续开发可以采纳评论");
            return;
        }
        const auto& input = req["feedback"];
        const std::string kind = js(p, "kind"), plugin = js(p, "plugin_id");
        const long long rid = reqInt(input, "review_id", 0);
        const std::string version = reqStr(input, "fix_version");
        if (rid <= 0 || !pluginrepo::validVersion(version) ||
            !pluginplatform::validSemver(version)) {
            apiBad(ctx, "需要有效的评论和修复版本");
            return;
        }
        const bool manage = canManageAll(d, a);
        long long developer = 0;
        bool exists = false;
        std::string err, role, latest;
        if (!d.db->pluginProfileOwner(kind, plugin, developer, exists) ||
            !d.db->pluginVersionMaxPublished(kind, plugin, latest)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件归属或版本失败");
            return;
        }
        if (!exists || (!manage && (developer <= 0 ||
            !d.db->pluginDevMemberRole(developer, a.id, role, err) || role.empty()))) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "只能采纳所属插件的反馈");
            return;
        }
        if (latest.empty() || pluginplatform::compareSemver(version, latest) <= 0) {
            apiBad(ctx, latest.empty() ? "只能迭代已有发布版本的插件" : "修复版本必须大于 " + latest);
            return;
        }
        json projects;
        if (!d.db->pluginIdeFeedbackProjects(kind, plugin, manage ? 0 : a.id, a.id, a.token_id, projects) ||
            !d.db->pluginIdeFeedbackReview(kind, plugin, rid, feedback)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取反馈或关联项目失败");
            return;
        }
        if (std::none_of(projects.begin(), projects.end(), [&](const json& r) { return reqInt(r, "id", 0) == id; })) {
            apiError(ctx, HTTP_STATUS_CONFLICT, "请选择该插件关联的可续开发项目");
            return;
        }
        if (!feedback.is_object() || ideAiTrim(js(feedback, "content")).empty() ||
            reqInt(feedback, "updated_ms", 0) != reqInt(input, "updated_ms", -1)) {
            apiError(ctx, HTTP_STATUS_CONFLICT, "评论已变更、被隐藏或没有反馈内容，请刷新重试");
            return;
        }
        const auto& spec = p.at("spec");
        const auto base_version = js(spec.value("plugin", json::object()), "version");
        const std::string spec_sha256 = rtutil::sha256Hex(spec.dump());
        if (reqStr(input, "base_version") != base_version ||
            reqInt(input, "project_updated_ms", -1) != reqInt(p, "updated_ms", 0)) {
            apiError(ctx, HTTP_STATUS_CONFLICT, "项目基线已变更，请重新打开该反馈");
            return;
        }
        json feedback_context{{"review_text", js(feedback, "content")},
                               {"review_id", rid}, {"updated_ms", reqInt(feedback, "updated_ms", 0)}};
        const json attachments = feedback.value("attachments", json::array());
        if (!attachments.is_array()) {
            apiError(ctx, HTTP_STATUS_CONFLICT, "评论截图数据损坏，请刷新重试");
            return;
        }
        if (!attachments.empty()) {
            const long long confirmation_id = reqInt(input, "confirmation_id", 0);
            json confirmation;
            if (!d.db->pluginFeedbackConfirmationGet(confirmation_id, kind, plugin, rid, id, intent,
                                                     spec_sha256, confirmation)) {
                apiError(ctx, HTTP_STATUS_CONFLICT, "截图分析尚未由维护者确认，或确认内容已过期");
                return;
            }
            feedback_context["visual_analysis"] = confirmation;
        }
        feedback_context["source_baseline"] = json{{"version", base_version},
                                                        {"sha256", rtutil::sha256Hex(js(spec, "source"))},
                                                        {"bytes", (long long)js(spec, "source").size()}};
        feedback_context["maintainer_intent"] = intent;
        feedback.update(json{{"kind", kind}, {"plugin_id", plugin}, {"review_id", rid},
                             {"fix_version", version}, {"base_version", base_version},
                             {"spec_sha256", spec_sha256},
                             {"context", feedback_context}});

        std::vector<AdminDb::ReviewImage> feedback_images;
        if (!attachments.empty()) {
            json analysis_input;
            if (!d.db->pluginReviewAnalysisInput(kind, plugin, rid, analysis_input, feedback_images) ||
                feedback_images.size() != attachments.size()) {
                apiError(ctx, HTTP_STATUS_CONFLICT, "反馈截图读取失败，未写入项目会话");
                return;
            }
            for (size_t i = 0; i < feedback_images.size(); ++i)
                feedback_images[i].annotations = attachments[i].value("annotations", json::array());
        }
        std::string message_out, message_err;
        if (!d.db->pluginIdeMessageAppend(
                id, a.id, "user", "feedback", "feedback",
                js(feedback_context, "review_text"), feedback_context,
                feedback_images.empty() ? nullptr : &feedback_images,
                message_out, message_err)) {
            apiError(ctx, HTTP_STATUS_CONFLICT,
                     message_err.empty() ? "写入反馈会话失败" : message_err);
            return;
        }
        const json message = json::parse(message_out, nullptr, false);
        feedback_message_id = message.is_object() ? message.value("id", 0LL) : 0;
        if (feedback_message_id <= 0) {
            apiError(ctx, HTTP_STATUS_CONFLICT, "写入反馈会话失败");
            return;
        }
    }
    bool has_publish = false, has_deploy = false;
    for (const auto& s : stages) {
        if (s == "publish") has_publish = true;
        if (s == "deploy") has_deploy = true;
    }
    if (has_publish && !(actorPermAllowed(a, "plugin.write") ||
                         actorPermAllowed(a, "plugin.publish"))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "缺少 plugin.publish / plugin.write 权限");
        return;
    }
    if (has_deploy && !has_publish && !actorPermAllowed(a, "plugin.write")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "缺少 plugin.write 权限");
        return;
    }
    const json target = confirmation_id > 0 ? confirmation_target : collectIdeTarget(req);
    if (!target.contains("devid") || js(target, "devid").empty()) {
        apiBad(ctx, "请选择目标设备（devid）");
        return;
    }
    if (!ownsDevidIn(d, js(target, "devid"))) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "目标设备不在授权范围内");
        return;
    }
    json opts = json::object();
    opts["devid"] = js(target, "devid");
    opts["agent"] = js(target, "agent");
    opts["model"] = js(target, "model");
    opts["mode"] = js(target, "mode");
    opts["permission_mode"] = js(target, "permission_mode");
    if (feedback.is_object()) {
        const auto provider = js(target, "agent");
        if (provider != "codebuddy" && provider != "kimi" && provider != "deepseek") {
            apiBad(ctx, "反馈迭代要求可用的 CodeBuddy、Kimi 或 DeepSeek 编程 Agent");
            return;
        }
        opts["permission_mode"] = provider == "deepseek" ? "read-only" : "plan";
    }
    const auto requested_arch = reqStr(req, "arch");
    if (!requested_arch.empty() && requested_arch != "all") opts["arch"] = requested_arch;
    const std::string target_device = js(target, "devid");
    if (d.relay) {
        const std::string device_arch = callRelayVia(d, [d, target_device]() { return d.relay->agentArch(target_device.c_str()); });
        if (device_arch == "x86_64" || device_arch == "armv7l" || device_arch == "aarch64")
            opts["device_arch"] = device_arch;
    }
    opts["publish"] = has_publish;
    opts["deploy"] = has_deploy;
    opts["auto_publish"] = ideAutoPublishRequested(req);
    opts["auto_deploy"] = ideAutoDeployRequested(req);
    opts["wait_deploy"] = reqBool(req, "wait_deploy", true);
    if (reqBool(req, "suggested_new_project", false)) opts["suggested_new_project"] = true;
    if (req.contains("publisher") && req["publisher"].is_string())
        opts["publisher"] = req["publisher"];
    if (req.contains("changelog") && req["changelog"].is_string())
        opts["changelog"] = req["changelog"];
    if (req.contains("deploy_devids") && req["deploy_devids"].is_array())
        opts["deploy_devids"] = req["deploy_devids"];
    else
        opts["deploy_devids"] = json::array({js(target, "devid")});
    if (req.contains("max_fix")) opts["max_fix"] = reqInt(req, "max_fix", 2);
    opts["verify_ai"] = reqBool(req, "verify_ai", false);
    if (revise) opts["revise"] = true;
    if (conversation_message_id > 0) opts["conversation_message_id"] = conversation_message_id;
    if (feedback.is_object()) opts["feedback"] = feedback;
    if (feedback_message_id > 0) opts["conversation_message_id"] = feedback_message_id;
    if (req.contains("kind_hint") && req["kind_hint"].is_string())
        opts["kind_hint"] = req["kind_hint"];
    if (target.contains("timeout_ms")) opts["timeout_ms"] = reqInt(target, "timeout_ms", 1800000);
    if (confirmation_id > 0) {
        opts = std::move(confirmation_target);
        opts.erase("conversation_message_id");
        if (conversation_message_id > 0) opts["conversation_message_id"] = conversation_message_id;
        opts["confirmation_job_id"] = confirmation_id;
        opts["clarification_context"] = std::move(clarification_context);
    }
    long long job_id = 0;
    std::string jerr;
    if (!pluginidepipeline::start(d, a, actor_label, id, opts, intent, stages, opts, job_id,
                                  jerr)) {
        if (jerr == "项目有进行中的开发任务" || jerr == "盲测项目不允许再次开发" ||
            jerr == "该反馈已有进行中的迭代" || jerr == "该反馈已有提交或发布的修复" ||
            jerr == "请先补充当前任务的需求" || jerr == "待确认任务已不是当前任务")
            apiError(ctx, HTTP_STATUS_CONFLICT, jerr);
        else if (jerr == "项目不存在") apiNotFound(ctx, jerr);
        else
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR,
                     jerr.empty() ? "创建流水线作业失败" : jerr);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.pipeline",
               "start project=" + std::to_string(id) + " job=" + std::to_string(job_id) +
                   " devid=" + js(target, "devid") + " agent=" + js(target, "agent") +
                   " mode=" + js(target, "mode") + " permission_mode=" + js(target, "permission_mode") +
                   " stages=" + std::to_string((int)stages.size()));
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"job_id", job_id}, {"stages", stages}}}});
}

bool loadJobAllowed(const AdminDeps& d, const AdminActor& a, const HttpContextPtr& ctx,
                    json& job) {
    long long jid = atoll(ctx->param("job_id").c_str());
    if (jid <= 0) {
        apiNotFound(ctx, "作业不存在");
        return false;
    }
    std::string out;
    bool found = false;
    if (!d.db->pluginIdeJobGet(jid, out, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取作业失败");
        return false;
    }
    if (!found) {
        apiNotFound(ctx, "作业不存在");
        return false;
    }
    job = json::parse(out, nullptr, false);
    if (!job.is_object()) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "作业数据损坏");
        return false;
    }
    long long owner = job.value("owner_user_id", 0LL);
    if (!canManageAll(d, a) && (a.id <= 0 || owner != a.id)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权查看该作业");
        return false;
    }
    return true;
}

void handleEvaluationStart(const AdminDeps& d, const HttpContextPtr& ctx) {
    const AdminActor actor = currentActorSnapshot();
    const json req = reqBodyObj(ctx);
    for (const auto& field : {"project_id", "spec", "source", "intent", "publish", "deploy", "stages", "revise"}) {
        if (req.contains(field)) {
            apiBad(ctx, std::string("盲测请求不接受字段: ") + field);
            return;
        }
    }
    const std::string benchmark = reqStr(req, "benchmark");
    if (benchmark != pluginideeval::kStorageBenchmark) {
        apiBad(ctx, "未知的盲测基准");
        return;
    }
    const std::string intent = R"REQ(实现一个 Linux rtunnel Agent 存储信息插件，插件 ID 用 ide-bench-storage。只声明两个无参数、只读操作 about 和 mounts；未知操作应返回失败。about 返回 data.text，说明容量表与复用的文件管理功能。mounts 返回 data.rows/count。读取 /proc/mounts，解码设备和路径中的八进制转义 040/011/012/134；只接受设备来源 /dev/ 或真实文件系统 ext2/ext3/ext4/xfs/btrfs/f2fs/vfat/exfat/ntfs/ntfs3/overlay/ubifs/jffs2/nfs/nfs4/cifs/iso9660，排除 tmpfs/devtmpfs/proc/sysfs/squashfs 与 /dev/loop*。按挂载点去重并按路径升序；statvfs 失败的挂载点跳过。每行字段 mount、fstype、dev、total_kb、used_kb、free_kb、use_pct、readonly。总量用 f_blocks，可用用 f_bavail，乘 f_frsize（为零用 f_bsize）后转为 KiB；已用为总量减可用且不为负数；使用率为向下取整的整数百分比，总量为零则返回零。只读状态用 ST_RDONLY。读挂载表失败须区别于无有效挂载点。不要扫描目录或启动后台任务。
操作显示名固定为「插件说明」和「挂载点容量」；about 用宿主默认超时，mounts 用 8000 ms。不要额外设置操作权限。
界面使用宿主 Element Plus schema：分组「快照」、标题「存储」、顺序 90。使用显式文件页签（ID files、名称「文件」），内有两张通栏卡片：
1. storage-mounts，标题「挂载点」，说明「容量每 15 秒刷新；点击行切换下方文件管理的根目录」，空态「没有可显示的挂载点」。每页 10 行、每 15 秒刷新、读取 mounts 的 rows，按 mount 单选并自动选中。依次展示：挂载点（mount，min_width 160，mono）、类型（fstype，width 100，不设 format）、设备（dev，min_width 160，mono）、总量/已用/可用（total_kb/used_kb/free_kb，各 width 110，kbytes）、使用率（use_pct，width 120，progress，80/90 阈值）。
2. storage-files，标题「文件管理」，说明「点击上方挂载点切换当前根目录；与设备详情「文件」页签共用 FileManagerCard + fs-ui（走设备 fs WS 通道，权限与设备文件页一致）」。复用宿主 fs 卡片，根路径随当前所选行的 mount 切换，不实现文件操作接口或另写前端。
返还完整规格、真实实现和可验证契约。)REQ";
    json opts = collectIdeTarget(req);
    if (req.contains("target") && req.at("target").is_object()) {
        for (const auto& field : {"devid", "agent", "model", "mode", "permission_mode", "timeout_ms"}) {
            if (req.at("target").contains(field) && req.contains(field) &&
                req.at("target").at(field) != req.at(field)) {
                apiBad(ctx, std::string("target 与顶层字段不一致: ") + field);
                return;
            }
        }
    }
    const std::string devid = js(opts, "devid");
    if (devid.empty() || js(opts, "agent").empty() || js(opts, "model").empty() ||
        js(opts, "model") == "__default__" || js(opts, "permission_mode").empty()) {
        apiBad(ctx, "盲测必须固定目标设备、编程 Agent、模型和执行权限");
        return;
    }
    if (!actorOwnsDevidIde(d, actor, devid)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "目标设备不在授权范围内");
        return;
    }
    opts = json{{"devid", devid}, {"agent", js(opts, "agent")}, {"model", js(opts, "model")},
                {"mode", js(opts, "mode")}, {"permission_mode", js(opts, "permission_mode")},
                {"timeout_ms", reqInt(opts, "timeout_ms", 1800000)}, {"arch", "x86_64"},
                {"kind_hint", "agent"}, {"max_fix", 2}, {"verify_ai", false}};
    const json picks = req.contains("prompt_versions") && req.at("prompt_versions").is_object()
                           ? req.at("prompt_versions") : json::object();
    if (req.contains("prompt_versions") && !req.at("prompt_versions").is_object()) {
        apiBad(ctx, "prompt_versions 必须是对象");
        return;
    }
    const std::set<std::string> ai_stages{"generate", "develop", "verify", "compile_fix"};
    for (auto it = picks.begin(); it != picks.end(); ++it) {
        if (!ai_stages.count(it.key()) || !it.value().is_object() || reqInt(it.value(), "id", 0) <= 0 ||
            reqStr(it.value(), "sha256").size() != 64) {
            apiBad(ctx, "无效的盲测提示词版本，须指定有效阶段、ID 和正文 SHA-256");
            return;
        }
    }
    json snapshots = json::object(), selected = json::object();
    for (const auto& stage : ai_stages) {
        pluginideprompt::ActivePrompt prompt;
        std::string err;
        if (picks.contains(stage)) {
            const json& pick = picks.at(stage);
            const long long id = reqInt(pick, "id", 0);
            bool found = false;
            std::string raw;
            if (!d.db->pluginIdePromptGet(id, raw, found)) {
                apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取提示词失败");
                return;
            }
            const json row = json::parse(raw, nullptr, false);
            if (!found || js(row, "stage") != stage) {
                apiBad(ctx, "提示词不属于所选阶段: " + stage);
                return;
            }
            prompt.id = id;
            prompt.stage = stage;
            prompt.version = row.at("version").get<int>();
            prompt.name = js(row, "name");
            prompt.content = js(row, "content");
            if (rtutil::sha256Hex(prompt.content) != reqStr(pick, "sha256")) {
                apiError(ctx, HTTP_STATUS_CONFLICT, "提示词正文已变化: " + stage);
                return;
            }
        } else if (!pluginideprompt::activePrompt(*d.db, stage, actor.username, prompt, err)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
            return;
        }
        selected[stage] = json{{"id", prompt.id}, {"version", prompt.version},
                                {"sha256", rtutil::sha256Hex(prompt.content)}};
        snapshots[stage] = selected.at(stage);
        snapshots[stage]["stage"] = stage;
        snapshots[stage]["name"] = prompt.name;
        snapshots[stage]["content"] = prompt.content;
    }
    const json evaluation{{"benchmark", benchmark}, {"intent_sha256", rtutil::sha256Hex(intent)},
                          {"prompts", selected}};
    json public_target = opts;
    public_target["evaluation"] = evaluation;
    const std::vector<std::string> stages{"generate", "skeleton", "develop", "verify", "compile", "package", "evaluation"};
    long long project_id = 0, job_id = 0;
    std::string err;
    if (!pluginidepipeline::start(d, actor, currentActorLabel(), project_id, opts, intent, stages,
                                  public_target, job_id, err, snapshots)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    writeAudit(d, actor.username, "plugin.ide.evaluation.start",
               "benchmark=" + benchmark + " project=" + std::to_string(project_id) + " job=" + std::to_string(job_id));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"project_id", project_id}, {"job_id", job_id},
                                                {"stages", stages}, {"evaluation", evaluation}}}});
}

void handlePipelineArtifact(const AdminDeps& d, const HttpContextPtr& ctx) {
    const AdminActor actor = currentActorSnapshot();
    json job;
    if (!loadJobAllowed(d, actor, ctx, job)) return;
    std::string filename, sha, bytes, err;
    if (!pluginidepipeline::readArtifact(d, job, filename, sha, bytes, err)) {
        if (err.empty()) apiNotFound(ctx, "作业没有可下载制品");
        else apiError(ctx, HTTP_STATUS_CONFLICT, err);
        return;
    }
    ctx->response->content_type = APPLICATION_OCTET_STREAM;
    ctx->response->headers["Content-Type"] = "application/gzip";
    ctx->response->headers["Content-Disposition"] = "attachment; filename=\"" + filename + "\"";
    ctx->response->headers["X-Package-SHA256"] = sha;
    ctx->response->headers["Cache-Control"] = "no-store";
    ctx->send(bytes);
}

void handleFeedbackPublish(const AdminDeps& d, const HttpContextPtr& ctx) {
    const auto actor = currentActorSnapshot();
    json job;
    if (!loadJobAllowed(d, actor, ctx, job)) return;
    const auto req = reqBodyObj(ctx);
    const std::string verification = ideAiTrim(reqStr(req, "verification"));
    const std::string changelog = ideAiTrim(reqStr(req, "changelog"));
    if (verification.empty() || verification.size() > 4000 || changelog.empty() || changelog.size() > 4000) {
        apiBad(ctx, "请填写已执行的问题回归及结果、更新说明（各最多 4000 字节）");
        return;
    }
    int status = 200;
    std::string err;
    json result;
    if (!pluginidepipeline::publishFeedbackArtifact(d, actor, job, verification, changelog, result, status, err)) {
        apiError(ctx, status, err.empty() ? "提交修复版本失败" : err);
        return;
    }
    const auto pid = reqInt(job, "project_id", 0), jid = reqInt(job, "id", 0);
    recordIdeEvent(d, pid, actor.username, "backend", "project.publish", "提交反馈修复版本", 4,
                   json{{"job_id", jid}, {"state", js(result, "state")}, {"verification", verification},
                        {"version", js(result.value("data", json::object()), "version")}}, json());
    const auto feedback = job.value("target", json::object()).value("feedback", json::object());
    const long long review_id = reqInt(feedback, "review_id", 0);
    if (review_id > 0) {
        std::string event_err;
        d.db->pluginFeedbackEventAdd(review_id, jid, "candidate.submitted", actor.id,
                                     json{{"job_id", jid}, {"project_id", pid},
                                          {"version", js(result.value("data", json::object()), "version")},
                                          {"verification", verification}, {"changelog", changelog},
                                          {"state", js(result, "state")}}, event_err);
    }
    writeAudit(d, actor.username, "plugin.ide.feedback.publish", "project=" + std::to_string(pid) + " job=" + std::to_string(jid));
    apiJson(ctx, result);
}

void handlePipelineAll(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    std::string status = ctx->param("status");
    std::string devid = ctx->param("devid");
    long long pid = atoll(ctx->param("project_id").c_str());
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    bool manage_all = canManageAll(d, a);
    if (!manage_all && a.id <= 0) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权查看开发任务");
        return;
    }
    long long owner = manage_all ? 0 : a.id;
    std::string out;
    if (!d.db->pluginIdeJobListAll(status, devid, pid, owner, page, page_size, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询流水线作业失败");
        return;
    }
    json data = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", data.is_object() ? data : json::object()}});
}

void handlePipelineCancel(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    json job;
    if (!loadJobAllowed(d, a, ctx, job)) return;
    std::string status = job.value("status", std::string());
    if (status != "queued" && status != "running") {
        apiError(ctx, HTTP_STATUS_CONFLICT, "流水线已经结束");
        return;
    }
    long long id = atoll(ctx->param("job_id").c_str());
    bool changed = false;
    std::string err;
    if (!d.db->pluginIdeJobRequestCancel(id, changed, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "请求取消失败" : err);
        return;
    }
    if (!changed) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "流水线已经结束");
        return;
    }
    writeAudit(d, a.username, "plugin.ide.pipeline.cancel", "job=" + std::to_string(id));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"job_id", id}, {"cancel_requested", true}, {"changed", changed}}}});
}

void handlePipelineGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    json job;
    if (!loadJobAllowed(d, a, ctx, job)) return;
    std::string state;
    if (job.at("target").contains("feedback") &&
        !d.db->pluginIdeFeedbackRelease(reqInt(job, "id", 0), state)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取反馈发布状态失败");
        return;
    }
    if (!state.empty()) job["feedback_release"] = state;
    apiJson(ctx, json{{"ok", true}, {"data", job}});
}

void handlePipelineList(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权查看该项目");
        return;
    }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::string out;
    if (!d.db->pluginIdeJobList(id, page, page_size, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询流水线作业失败");
        return;
    }
    json j = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", j.is_object() ? j : json::object()}});
}

} // namespace

namespace pluginideprompt {
std::string ideDefaultGeneratePrompt() { return ideAiSystemPrompt(); }
} // namespace pluginideprompt

void AdminServer::registerPluginIdeRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/hosts", ::handleHosts);
    onRoute(d, "plugin.read", "POST", "/api/v1/plugin-ide/analyze", ::handleAnalyze);
    onRouteAsync(d, "plugin.read", "POST", "/api/v1/plugin-ide/ai", ::handleIdeAi);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects", ::handleProjectsList);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/projects",
            ::handleProjectCreate);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id", ::handleProjectGet);
    onRoute(d, "plugin.publish|plugin.write", "PATCH", "/api/v1/plugin-ide/projects/:id",
            ::handleProjectUpdate);
    onRoute(d, "plugin.publish|plugin.write", "DELETE", "/api/v1/plugin-ide/projects/:id",
            ::handleProjectDelete);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/download",
            ::handleProjectDownload);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/messages",
            ::handleProjectMessagesList);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/projects/:id/messages",
            ::handleProjectMessageAppend);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/messages/:message_id/attachments/:attachment_id",
            ::handleProjectMessageAttachment);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/events",
            ::handleProjectEventsList);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/events/:eid",
            ::handleProjectEventGet);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/projects/:id/events",
            ::handleProjectEventsAppend);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/targets", ::handleIdeTargets);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/target", ::handleIdeTargetGet);
    onRoute(d, "plugin.read", "PUT", "/api/v1/plugin-ide/target", ::handleIdeTargetSet);
    onRoute(d, "plugin.read", "POST", "/api/v1/plugin-ide/verify", ::handleIdeVerify);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/prompts", ::handlePromptsList);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/prompts",
            ::handlePromptCreate);
    onRoute(d, "plugin.publish|plugin.write", "PATCH", "/api/v1/plugin-ide/prompts/:id",
            ::handlePromptPatch);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/prompts/runs", ::handlePromptRuns);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/prompts/:id/evaluations", ::handlePromptEvaluations);
    onRoute(d, "plugin.read", "POST", "/api/v1/plugin-ide/prompts/evaluations", ::handlePromptEvaluationReport);
    onRouteAsync(d, "plugin.read", "POST", "/api/v1/plugin-ide/prompts/iterate",
                 ::handlePromptIterate);
    onRoute(d, "plugin.publish|plugin.write", "POST",
            "/api/v1/plugin-ide/prompts/:id/activate", ::handlePromptActivate);
    onRoute(d, "plugin.publish|plugin.write", "DELETE", "/api/v1/plugin-ide/prompts/:id",
            ::handlePromptDelete);
    onRoute(d, "plugin.read", "POST", "/api/v1/plugin-ide/projects/:id/compile",
            ::handleProjectCompile);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/projects/:id/publish",
            ::handleProjectPublish);
    onRoute(d, "plugin.write", "POST", "/api/v1/plugin-ide/projects/:id/deploy",
            ::handleProjectDeploy);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/projects/:id/pipeline",
            ::handlePipelineStart);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/pipeline",
            ::handlePipelineList);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/evaluations",
            ::handleEvaluationStart);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/pipeline/:job_id/feedback-publish",
            ::handleFeedbackPublish);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/pipeline/:job_id/artifact",
            ::handlePipelineArtifact);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/pipeline",
            ::handlePipelineAll);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/pipeline/:job_id",
            ::handlePipelineGet);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/pipeline/:job_id/cancel",
            ::handlePipelineCancel);
}

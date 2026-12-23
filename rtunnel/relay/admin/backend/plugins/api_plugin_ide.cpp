// 插件 IDE：三类宿主框架目录、表单规格分析预览、项目草稿 CRUD 与项目包下载。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "ai/ai_internal.hpp"
#include "plugins/plugin_ide.hpp"
#include "plugins/plugin_repo.hpp"
#include "common/sha256.hpp"

#include "cpputil/json.hpp"

#include <cstdlib>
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
    return a.super || hasPermIn(d, "plugin.write") || a.id == 0;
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
        "plugin.id 不要用 demo-hello 之类常见占位名；plugin.description 写清能力与边界，<=500 字。\n"
        "3. requirements 全部使用中文并有实质内容：background/goal/users/inputs/outputs/non_goals/constraints/"
        "acceptance 都要填，scenarios 2-4 条业务场景；verification.scenarios 2-4 条，含 name/steps/expected。\n"
        "4. ops 必须 1-6 个，覆盖需求但不要凑数；name 小写字母开头、a-z0-9_、<=40 位且互不重复；"
        "title <=80 字，description <=500 字，timeout_ms 在 100-120000；params/returns 各 <=20，desc <=200 字。"
        "只有会改变状态/写入数据/执行动作的 op 才写 write=true，纯查询写 false。"
        "select 参数可以附加 options:[{\"label\":\"\",\"value\":\"\"}]。\n"
        "5. ui.cards 1-4 张，id 小写字母开头、a-z0-9-、<=40 位且唯一，title <=80 字；每张卡片只能引用 ops 里已声明的 op：\n"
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

int handleIdeAi(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (!hasPermIn(d, "ai.chat")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 ai.chat 权限才能使用 AI 辅助开发");
        return (int)ctx->response->status_code;
    }
    AdminActor snap = currentActorSnapshot();
    AiProfile prof = loadAiProfile(*d.db, d.cfg->db_path, aiSubject(snap));
    prof.actor = snap;
    prof.actor_set = true;
    prof.actor_label = currentActorLabel();
    if (prof.actor_label.empty()) prof.actor_label = "anonymous";
    if (!prof.ready()) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, prof.missing());
        return (int)ctx->response->status_code;
    }
    json req = reqBodyObj(ctx);
    std::string mode = ideAiTrim(reqStr(req, "mode", "generate"));
    if (mode.empty()) mode = "generate";
    if (mode != "generate" && mode != "refine") {
        apiBad(ctx, "mode 只能是 generate 或 refine");
        return (int)ctx->response->status_code;
    }
    std::string intent = clampText(ideAiTrim(reqStr(req, "intent")), 3000);
    json current = req.contains("spec") && req["spec"].is_object() ? req["spec"] : json::object();
    if (mode == "generate" && intent.empty()) {
        apiBad(ctx, "请先描述插件需求（intent）");
        return (int)ctx->response->status_code;
    }
    json currentDump = current;
    if (mode == "refine" && current.empty()) {
        apiBad(ctx, "完善当前方案需要提供 spec");
        return (int)ctx->response->status_code;
    }
    if (currentDump.dump().size() > 80 * 1024) {
        apiBad(ctx, "当前方案过大，请精简后再让 AI 优化");
        return (int)ctx->response->status_code;
    }
    std::string kindHint = ideAiTrim(reqStr(req, "kind", "agent"));
    if (mode == "refine") {
        std::string sk = ideAiTrim(js(current, "kind"));
        if (!sk.empty()) kindHint = sk;
    }
    if (!pluginrepo::validKind(kindHint)) kindHint = "agent";
    if (intent.empty()) {
        intent = "检查当前方案，补齐缺失的需求、操作、界面与验证内容，并修正不一致；保持原有意图与已填对的字段。";
    }

    json compactTax;
    pluginplatform::Taxonomy taxCopy;
    if (!buildIdeAiContext(d, compactTax, taxCopy)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return (int)ctx->response->status_code;
    }
    json hosts = json::array();
    const json& hc = pluginide::hostCatalog();
    if (hc.contains("hosts") && hc["hosts"].is_array()) {
        for (const auto& h : hc["hosts"]) {
            if (!h.is_object()) continue;
            hosts.push_back(json{{"kind", js(h, "kind")}, {"name", js(h, "name")},
                                 {"host", js(h, "host")}, {"abilities", h.value("abilities", json::object())},
                                 {"defaults", h.value("defaults", json::object())},
                                 {"permissions", h.value("permissions", json::array())}});
        }
    }
    json payload = json::object();
    payload["mode"] = mode;
    payload["kind_hint"] = kindHint;
    payload["intent"] = intent;
    payload["taxonomy"] = compactTax;
    payload["hosts"] = hosts;
    payload["limits"] = hc.value("limits", json::object());
    if (mode == "refine") payload["current_spec"] = current;

    json messages = json::array({
        json{{"role", "system"}, {"content", ideAiSystemPrompt()}},
        json{{"role", "user"}, {"content", ideAiDump(payload)}},
    });
    std::string model = prof.model.empty() ? prof.provider : prof.model;
    std::string actor = currentActorLabel();
    if (actor.empty()) actor = "anonymous";

    if (!d.spawn([d, ctx, prof, model, messages, mode, taxCopy, actor, kindHint, current]() {
            json msgs = messages;
            int maxTok = 6144;
            json finalSpec = json::object(), finalAnalysis = json::object(), finalOut = json::object();
            std::string lastViolation;
            bool got = false;
            for (int attempt = 0; attempt < 2 && !got; ++attempt) {
                json doc;
                std::string err;
                if (!aiModelJson(d, prof, msgs, maxTok, 0.2, 120, doc, err)) {
                    json resp;
                    resp["error"] = err;
                    sendIfRunning(d, ctx, HTTP_STATUS_BAD_GATEWAY, ideAiDump(resp));
                    aiAudit(*d.audit, "ai:assistant|" + actor, "plugin.ide.ai", "plugin", "-",
                            "error", clampText(err, 200), "");
                    return;
                }
                std::string content, finish;
                if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty()) {
                    json ch = doc["choices"][0];
                    finish = ch.value("finish_reason", std::string());
                    json msg = ch.contains("message") && ch["message"].is_object()
                                   ? ch["message"] : json::object();
                    if (msg.contains("content") && msg["content"].is_string())
                        content = msg["content"].get<std::string>();
                }
                json out = parseIdeJson(content);
                json rawSpec = out.contains("spec") && out["spec"].is_object()
                                   ? out["spec"] : json::object();
                if (rawSpec.empty() && out.contains("plugin") && out.contains("ops")) rawSpec = out;
                if (rawSpec.empty()) {
                    lastViolation = finish == "length" ? "模型输出被截断，未形成完整 JSON"
                                                       : "模型没有返回可用的 spec 对象";
                    if (attempt == 0) {
                        if (finish == "length") maxTok = 8192;
                        msgs.push_back(json{{"role", "assistant"},
                                            {"content", content.empty() ? std::string("（空）") : content}});
                        msgs.push_back(json{{"role", "user"},
                                            {"content", finish == "length"
                                                ? "输出被截断了。请直接输出完整 JSON，精简说明文字与无关字段，"
                                                  "只保留必要内容，spec 必须完整闭合。"
                                                : "上一条没有返回可用的 JSON。只输出那一个 JSON 对象，"
                                                  "包含 summary、notes、spec，不要任何解释、前后缀或 markdown。"}});
                        continue;
                    }
                    break;
                }
                if (mode == "refine" && rawSpec.is_object() && current.is_object()) {
                    fillSpecFromCurrent(rawSpec, current);
                }
                if (mode == "refine" && rawSpec.is_object() && current.is_object() &&
                    current.contains("source") && current["source"].is_string() &&
                    !current["source"].get<std::string>().empty() &&
                    (!rawSpec.contains("source") || !rawSpec["source"].is_string() ||
                     rawSpec["source"].get<std::string>().empty())) {
                    rawSpec["source"] = current["source"];
                }
                json spec, analysis;
                std::string nerr;
                if (!pluginide::normalizeSpec(rawSpec, taxCopy, spec, analysis, nerr)) {
                    lastViolation = nerr.empty() ? "spec 校验失败" : nerr;
                    if (attempt == 0) {
                        msgs.push_back(json{{"role", "assistant"}, {"content", content}});
                        msgs.push_back(json{{"role", "user"},
                                            {"content", "上一版 spec 未通过插件 IDE 校验：" + lastViolation +
                                                            "。请修正这一处并输出完整 JSON（格式与字段要求不变，"
                                                            "spec 要完整，不要只给 diff）。"}});
                        continue;
                    }
                    break;
                }
                finalSpec = spec;
                finalAnalysis = analysis;
                finalOut = out;
                got = true;
            }
            if (!got) {
                json resp;
                resp["error"] = "AI 生成的方案未通过校验：" +
                                (lastViolation.empty() ? std::string("没有给出可用方案") : lastViolation);
                sendIfRunning(d, ctx, HTTP_STATUS_UNPROCESSABLE_ENTITY, ideAiDump(resp));
                aiAudit(*d.audit, "ai:assistant|" + actor, "plugin.ide.ai", "plugin", "-",
                        "error", clampText(resp["error"].get<std::string>(), 200), "");
                return;
            }
            json notes = json::array();
            if (finalOut.contains("notes") && finalOut["notes"].is_array()) {
                for (const auto& n : finalOut["notes"]) {
                    if (notes.size() >= 4) break;
                    if (!n.is_string()) continue;
                    std::string s = clampText(ideAiTrim(n.get<std::string>()), 200);
                    if (!s.empty()) notes.push_back(s);
                }
            }
            json data;
            data["spec"] = finalSpec;
            data["analysis"] = finalAnalysis;
            data["summary"] = clampText(ideAiTrim(finalOut.value("summary", std::string())), 240);
            data["notes"] = notes;
            data["mode"] = mode;
            json resp;
            resp["ok"] = true;
            resp["data"] = data;
            resp["model"] = model;
            sendIfRunning(d, ctx, ideAiDump(resp));
            std::string pid = js(finalSpec, "kind") + "/" + js(finalSpec.value("plugin", json::object()), "id");
            aiAudit(*d.audit, "ai:assistant|" + actor, "plugin.ide.ai", "plugin", pid,
                    "ok", "mode=" + mode + " kind_hint=" + kindHint + " model=" + model, "");
        })) {
        apiError(ctx, HTTP_STATUS_SERVICE_UNAVAILABLE, "后台作业繁忙，请稍后再试");
        return (int)ctx->response->status_code;
    }
    return HTTP_STATUS_NEXT;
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
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json stored = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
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

} // namespace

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
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/events",
            ::handleProjectEventsList);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/events/:eid",
            ::handleProjectEventGet);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/projects/:id/events",
            ::handleProjectEventsAppend);
}

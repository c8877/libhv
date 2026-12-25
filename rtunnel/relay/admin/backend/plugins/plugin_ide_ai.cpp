// 插件 IDE 分阶段 AI 调用：目标设备编程 Agent / 全局模型 + 提示词库 + 运行统计。
#include "plugins/plugin_ide_ai.hpp"

#include "ai/ai_internal.hpp"
#include "plugins/plugin_ide.hpp"
#include "plugins/plugin_ide_prompts.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_service.hpp"

#include "cpputil/json.hpp"

#include <chrono>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

using nlohmann::json;

namespace pluginideai {

namespace {

std::string trimStr(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

std::string jstr(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}

bool jbool(const json& j, const char* k, bool def = false) {
    if (!j.is_object() || !j.contains(k) || !j[k].is_boolean()) return def;
    return j[k].get<bool>();
}

std::string actorLabelFor(const AdminActor& a, const std::string& given) {
    if (!given.empty()) return given;
    if (a.username.empty()) return "ai:assistant";
    std::string who = a.is_client ? "client:" + a.username : a.username;
    if (a.id > 0) who += "#" + std::to_string(a.id);
    if (!a.ai_actor.empty()) who = a.ai_actor + "|" + who;
    return who;
}

std::string ideDump(const json& j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

void fillFromCurrent(json& raw, const json& cur) {
    if (!raw.is_object() || !cur.is_object()) return;
    for (auto it = cur.begin(); it != cur.end(); ++it) {
        if (!raw.contains(it.key()) || raw[it.key()].is_null()) {
            raw[it.key()] = it.value();
        } else if (raw[it.key()].is_object() && it.value().is_object()) {
            fillFromCurrent(raw[it.key()], it.value());
        }
    }
}

json parseModelJson(const std::string& text) {
    size_t a = text.find('{');
    size_t b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return json::object();
    json j = json::parse(text.substr(a, b - a + 1), nullptr, false);
    return j.is_discarded() || !j.is_object() ? json::object() : j;
}

bool loadTaxonomyCompact(const AdminDeps& d, json& compact, std::string& err) {
    std::string tx;
    if (d.db == nullptr || !d.db->pluginTaxonomyJson(tx)) {
        err = "读取插件字典失败";
        return false;
    }
    json tj = json::parse(tx, nullptr, false);
    if (!tj.is_object()) {
        err = "插件字典数据损坏";
        return false;
    }
    json types = json::array(), cats = json::array(), tags = json::array();
    if (tj.contains("types") && tj["types"].is_array()) {
        for (const auto& t : tj["types"]) {
            if (!t.is_object() || !jbool(t, "enabled", true)) continue;
            std::string key = jstr(t, "key");
            if (key.empty()) continue;
            types.push_back(json{{"key", key}, {"name", jstr(t, "name", key)},
                                 {"description", jstr(t, "description")}});
        }
    }
    if (tj.contains("categories") && tj["categories"].is_array()) {
        for (const auto& c : tj["categories"]) {
            if (!c.is_object() || !jbool(c, "enabled", true)) continue;
            std::string key = jstr(c, "key"), tk = jstr(c, "type_key");
            if (key.empty() || tk.empty()) continue;
            cats.push_back(json{{"key", key}, {"type_key", tk}, {"name", jstr(c, "name", key)},
                                {"description", jstr(c, "description")}});
        }
    }
    if (tj.contains("tags") && tj["tags"].is_array()) {
        for (const auto& t : tj["tags"]) {
            if (tags.size() >= 80) break;
            if (!t.is_object()) continue;
            std::string tag = jstr(t, "tag");
            if (!tag.empty()) tags.push_back(tag);
        }
    }
    compact = json{{"types", types}, {"categories", cats}, {"tags", tags}};
    return true;
}

bool buildTaxonomy(const AdminDeps& d, pluginplatform::Taxonomy& tax, std::string& err) {
    std::string tx;
    if (d.db == nullptr || !d.db->pluginTaxonomyJson(tx)) {
        err = "读取插件字典失败";
        return false;
    }
    json tj = json::parse(tx, nullptr, false);
    if (!tj.is_object()) {
        err = "插件字典数据损坏";
        return false;
    }
    if (tj.contains("types") && tj["types"].is_array()) {
        for (const auto& t : tj["types"]) {
            if (!t.is_object() || !jbool(t, "enabled", true)) continue;
            std::string key = jstr(t, "key");
            if (!key.empty()) tax.types.push_back(key);
        }
    }
    if (tj.contains("categories") && tj["categories"].is_array()) {
        for (const auto& c : tj["categories"]) {
            if (!c.is_object() || !jbool(c, "enabled", true)) continue;
            std::string key = jstr(c, "key"), tk = jstr(c, "type_key");
            if (!key.empty() && !tk.empty()) tax.cat_type[key] = tk;
        }
    }
    return true;
}

json hostsPayload() {
    json hosts = json::array();
    const json& hc = pluginide::hostCatalog();
    if (hc.contains("hosts") && hc["hosts"].is_array()) {
        for (const auto& h : hc["hosts"]) {
            if (!h.is_object()) continue;
            hosts.push_back(json{{"kind", jstr(h, "kind")}, {"name", jstr(h, "name")},
                                 {"host", jstr(h, "host")},
                                 {"abilities", h.value("abilities", json::object())},
                                 {"defaults", h.value("defaults", json::object())},
                                 {"permissions", h.value("permissions", json::array())}});
        }
    }
    return hosts;
}

struct PreparedProfile {
    AiProfile prof;
    std::string model;
    std::string devid;
    std::string agent;
    int timeout_s = 120;
};

bool prepareProfile(const AdminDeps& d, const AdminActor& actor, const std::string& actor_label,
                    const json& target, PreparedProfile& out, std::string& err) {
    std::string devid = trimStr(jstr(target, "devid"));
    std::string agent = trimStr(jstr(target, "agent"));
    std::string model = trimStr(jstr(target, "model"));
    long long tmo_ms = 120000;
    if (target.contains("timeout_ms")) {
        if (target["timeout_ms"].is_number())
            tmo_ms = (long long)target["timeout_ms"].get<double>();
        else if (target["timeout_ms"].is_string())
            tmo_ms = atoll(target["timeout_ms"].get<std::string>().c_str());
    }
    if (tmo_ms < 5000) tmo_ms = 5000;
    if (tmo_ms > 3600000) tmo_ms = 3600000;
    out.timeout_s = (int)((tmo_ms + 999) / 1000);
    out.devid = devid;
    out.agent = agent;
    out.model = model;
    if (!devid.empty()) {
        out.prof = AiProfile();
        out.prof.is_agent = true;
        out.prof.provider = "agent-plugin";
        out.prof.agent_devid = devid;
        out.prof.agent_plugin = "coding-agent";
        out.prof.agent_op = jstr(target, "op", "run");
        if (out.prof.agent_op.empty()) out.prof.agent_op = "run";
        out.prof.agent_write = true;
        out.prof.agent_type = agent;
        out.prof.model = model;
    } else {
        out.prof = loadAiProfile(*d.db, d.cfg ? d.cfg->db_path : std::string(),
                                 aiSubject(actor));
        if (!model.empty()) out.prof.model = model;
        out.model = out.prof.model;
    }
    out.prof.actor = actor;
    out.prof.actor_set = true;
    out.prof.actor_label = actorLabelFor(actor, actor_label);
    if (!out.prof.ready()) {
        err = out.prof.missing();
        if (err.empty()) err = "AI target 未配置完整";
        return false;
    }
    return true;
}

} // namespace

bool callRaw(const AdminDeps& d, const AdminActor& actor, const std::string& actor_label,
             const json& target, const std::string& stage, const json& payload,
             const std::string& custom_system, const std::string& custom_user, int max_tokens,
             json& doc, std::string& content, std::string& model_used, long long& prompt_id,
             int& prompt_version, std::string& devid, std::string& agent, std::string& error) {
    error.clear();
    doc = json::object();
    content.clear();
    model_used.clear();
    prompt_id = 0;
    prompt_version = 0;
    PreparedProfile pp;
    if (!prepareProfile(d, actor, actor_label, target, pp, error)) return false;
    devid = pp.devid;
    agent = pp.agent;
    model_used = pp.model;

    json messages = json::array();
    messages.push_back(json{{"role", "system"}, {"content", custom_system}});
    messages.push_back(json{{"role", "user"}, {"content", custom_user}});
    (void)payload;
    (void)stage;
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    bool ok = aiModelJson(d, pp.prof, messages, max_tokens, 0.2, pp.timeout_s, doc, err);
    long long dur = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    if (!ok) {
        error = err.empty() ? "AI 调用失败" : err;
        return false;
    }
    if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty()) {
        const json& ch = doc["choices"][0];
        if (ch.contains("message") && ch["message"].is_object() &&
            ch["message"].contains("content") && ch["message"]["content"].is_string())
            content = ch["message"]["content"].get<std::string>();
    }
    if (doc.contains("model") && doc["model"].is_string() && !doc["model"].get<std::string>().empty())
        model_used = doc["model"].get<std::string>();
    if (content.empty()) {
        error = "模型没有返回内容";
        return false;
    }
    (void)dur;
    return true;
}

bool call(const AdminDeps& d, const Input& in, Output& out) {
    out = Output();
    std::string stage = trimStr(in.stage);
    if (stage.empty()) stage = "generate";
    out.devid = trimStr(jstr(in.target, "devid"));
    out.agent = trimStr(jstr(in.target, "agent"));

    PreparedProfile pp;
    std::string perr;
    if (!prepareProfile(d, in.actor, in.actor_label, in.target, pp, perr)) {
        out.error = perr;
        return false;
    }
    out.model = pp.model;
    if (out.model.empty()) out.model = pp.prof.model;
    if (out.model.empty()) out.model = pp.agent;
    if (out.model.empty()) out.model = pp.prof.provider;

    pluginideprompt::ActivePrompt ap;
    std::string ap_err;
    if (!pluginideprompt::activePrompt(*d.db, stage, in.actor.username.empty() ? "system"
                                                                               : in.actor.username,
                                       ap, ap_err)) {
        out.error = ap_err.empty() ? "读取提示词失败" : ap_err;
        return false;
    }
    out.prompt_id = ap.id;
    out.prompt_version = ap.version;

    std::string plugin_id = in.plugin_id;
    if (plugin_id.empty() && in.current.is_object() && in.current.contains("plugin") &&
        in.current["plugin"].is_object())
        plugin_id = jstr(in.current["plugin"], "id");
    std::map<std::string, std::string> vars;
    vars["intent"] = in.intent;
    vars["error"] = clampText(in.error, 8000);
    vars["kind"] = in.kind_hint;
    vars["plugin_id"] = plugin_id;
    vars["stage"] = stage;
    std::string system_prompt = pluginideprompt::render(ap.content, vars);
    if (system_prompt.empty()) system_prompt = pluginideprompt::builtinPrompt(stage);
    if (in.revise) system_prompt += pluginideprompt::revisionRules();

    json compact_tax;
    std::string terr;
    if (!loadTaxonomyCompact(d, compact_tax, terr)) {
        out.error = terr;
        return false;
    }
    json payload = json::object();
    payload["mode"] = stage == "generate" ? in.mode : stage;
    payload["stage"] = stage;
    if (in.revise) payload["revise"] = true;
    payload["kind_hint"] = in.kind_hint;
    payload["intent"] = in.intent;
    payload["taxonomy"] = compact_tax;
    payload["hosts"] = hostsPayload();
    payload["limits"] = pluginide::hostCatalog().value("limits", json::object());
    if (!in.error.empty()) payload["error"] = clampText(in.error, 8000);
    if (!in.intent.empty()) payload["intent"] = in.intent;
    if (in.current.is_object() && !in.current.empty()) payload["current_spec"] = in.current;
    if (in.project_id > 0) payload["project_id"] = in.project_id;

    json msgs = json::array({
        json{{"role", "system"}, {"content", system_prompt}},
        json{{"role", "user"}, {"content", ideDump(payload)}},
    });

    pluginplatform::Taxonomy tax;
    std::string tax_err;
    if (!buildTaxonomy(d, tax, tax_err)) {
        out.error = tax_err;
        return false;
    }

    auto t0 = std::chrono::steady_clock::now();
    int max_tok = 6144;
    json final_doc = json::object();
    json final_spec = json::object(), final_analysis = json::object();
    json final_issues = json::array();
    std::string final_content;
    bool got = false;
    std::string last_violation;

    for (int attempt = 0; attempt < 2 && !got; ++attempt) {
        json doc;
        std::string err;
        const bool completed = in.device_complete
            ? in.device_complete(msgs, pp.timeout_s * 1000, doc, err)
            : aiModelJson(d, pp.prof, msgs, max_tok, 0.2, pp.timeout_s, doc, err);
        if (!completed) {
            out.error = err.empty() ? "AI 调用失败" : err;
            break;
        }
        std::string content, finish;
        if (doc.contains("choices") && doc["choices"].is_array() && !doc["choices"].empty()) {
            const json& ch = doc["choices"][0];
            finish = ch.value("finish_reason", std::string());
            if (ch.contains("message") && ch["message"].is_object() &&
                ch["message"].contains("content") && ch["message"]["content"].is_string())
                content = ch["message"]["content"].get<std::string>();
        }
        if (doc.contains("model") && doc["model"].is_string() && !doc["model"].get<std::string>().empty())
            out.model = doc["model"].get<std::string>();
        if (content.empty()) {
            last_violation = "模型没有返回内容";
            break;
        }
        final_content = content;
        json parsed = parseModelJson(content);

        if (stage == "verify") {
            json issues = json::array();
            if (parsed.contains("issues") && parsed["issues"].is_array()) {
                for (const auto& it : parsed["issues"]) {
                    if (!it.is_object() || issues.size() >= 50) continue;
                    std::string sev = jstr(it, "severity", "warning");
                    if (sev != "error" && sev != "warning") sev = "warning";
                    std::string msg = clampText(trimStr(jstr(it, "message")), 500);
                    if (msg.empty()) continue;
                    issues.push_back(json{{"severity", sev}, {"message", msg}});
                }
            }
            final_doc = parsed;
            final_issues = issues;
            final_spec = json::object();
            final_analysis = json::object();
            got = true;
            break;
        }

        json raw_spec = parsed.contains("spec") && parsed["spec"].is_object() ? parsed["spec"]
                                                                               : json::object();
        if (raw_spec.empty() && parsed.contains("plugin") && parsed.contains("ops")) raw_spec = parsed;
        if (raw_spec.empty()) {
            last_violation = finish == "length" ? "模型输出被截断，未形成完整 JSON"
                                                : "模型没有返回可用的 spec 对象";
            if (attempt == 0) {
                if (finish == "length") max_tok = 8192;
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
        bool need_source = stage == "develop" || stage == "debug" || stage == "compile_fix";
        bool had_src = raw_spec.contains("source") && raw_spec["source"].is_string() &&
                       !raw_spec["source"].get<std::string>().empty();
        if (need_source && in.current.is_object() && !in.current.empty()) {
            fillFromCurrent(raw_spec, in.current);
            if (!had_src) raw_spec.erase("source");
        } else if (in.mode == "refine" && in.current.is_object()) {
            fillFromCurrent(raw_spec, in.current);
        }
        if (in.revise) {
            raw_spec["kind"] = in.current["kind"];
            raw_spec["plugin"] = in.current["plugin"];
        }
        if ((in.mode == "refine" || need_source) && in.current.is_object() &&
            in.current.contains("source") && in.current["source"].is_string() &&
            !in.current["source"].get<std::string>().empty() &&
            (!raw_spec.contains("source") || !raw_spec["source"].is_string() ||
             raw_spec["source"].get<std::string>().empty())) {
            raw_spec["source"] = in.current["source"];
        }
        json spec, analysis;
        std::string nerr;
        if (!pluginide::normalizeSpec(raw_spec, tax, spec, analysis, nerr)) {
            last_violation = nerr.empty() ? "spec 校验失败" : nerr;
            if (attempt == 0) {
                msgs.push_back(json{{"role", "assistant"}, {"content", content}});
                msgs.push_back(json{{"role", "user"},
                                    {"content", "上一版 spec 未通过插件 IDE 校验：" + last_violation +
                                                    "。请修正并输出完整 JSON（格式与字段要求不变，"
                                                    "spec 要完整，不要只给 diff）。"}});
                continue;
            }
            break;
        }
        if (need_source) {
            std::string src = spec.contains("source") && spec["source"].is_string()
                                  ? spec["source"].get<std::string>()
                                  : std::string();
            std::string sverr;
            if (!had_src) {
                sverr = "没有返回修复/实现后的完整 source";
            } else if (src.empty()) {
                sverr = "spec.source 为空，没有给出完整实现源码";
            } else if (in.revise && src == jstr(in.current, "source")) {
                sverr = "续开发未修改已有源码";
            } else if (src.find("TODO") != std::string::npos ||
                       src.find("未实现") != std::string::npos) {
                sverr = "源码仍残留 TODO/未实现 占位，必须实现完整逻辑";
            }
            if (!sverr.empty()) {
                last_violation = sverr;
                if (attempt == 0) {
                    msgs.push_back(json{{"role", "assistant"}, {"content", content}});
                    msgs.push_back(json{{"role", "user"},
                                        {"content", sverr + "。请输出包含修复后完整 source 的 JSON。"}});
                    continue;
                }
                break;
            }
        }
        final_doc = parsed;
        final_spec = spec;
        final_analysis = analysis;
        got = true;
    }

    long long dur = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    out.duration_ms = dur;
    if (!got) {
        out.error = out.error.empty()
                        ? ("AI 生成的方案未通过校验：" +
                           (last_violation.empty() ? std::string("没有给出可用方案") : last_violation))
                        : out.error;
        if (ap.id > 0 && d.db) {
            long long run_id = 0;
            std::string rerr;
            d.db->pluginIdePromptRecordRun(ap.id, stage, in.project_id, pp.devid, pp.agent,
                                           out.model, false, out.error, dur, "", in.actor.username,
                                           run_id, rerr);
        }
        return false;
    }

    out.raw_content = final_content;
    out.spec = final_spec;
    out.analysis = final_analysis;
    out.issues = final_issues;
    out.summary = clampText(trimStr(jstr(final_doc, "summary")), 240);
    if (final_doc.contains("notes") && final_doc["notes"].is_array()) {
        for (const auto& n : final_doc["notes"]) {
            if (out.notes.size() >= 4) break;
            if (!n.is_string()) continue;
            std::string s = clampText(trimStr(n.get<std::string>()), 200);
            if (!s.empty()) out.notes.push_back(s);
        }
    }
    if (ap.id > 0 && d.db) {
        long long run_id = 0;
        std::string rerr;
        std::string note = out.summary;
        if (note.empty() && stage == "verify") note = "issues=" + std::to_string(out.issues.size());
        d.db->pluginIdePromptRecordRun(ap.id, stage, in.project_id, pp.devid, pp.agent, out.model,
                                       true, "", dur, note, in.actor.username, run_id, rerr);
    }
    out.ok = true;
    return true;
}

} // namespace pluginideai

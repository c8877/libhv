// 插件 IDE 智能开发流水线实现：后台线程顺序执行阶段并落库作业/事件。
#include "plugins/plugin_ide_pipeline.hpp"

#include "core/admin_db.hpp"
#include "core/hash_util.hpp"
#include "plugins/plugin_ide.hpp"
#include "plugins/plugin_ide_ai.hpp"
#include "plugins/plugin_ide_compile.hpp"
#include "plugins/plugin_ide_prompts.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_publish.hpp"
#include "plugins/plugin_repo.hpp"
#include "common/fs_util.hpp"
#include "common/sha256.hpp"

#include "cpputil/json.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;

namespace pluginidepipeline {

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

long long jint(const json& j, const char* k, long long def = 0) {
    if (!j.is_object() || !j.contains(k)) return def;
    if (j[k].is_number_integer()) return j[k].get<long long>();
    if (j[k].is_number_unsigned()) return (long long)j[k].get<unsigned long long>();
    if (j[k].is_number_float()) return (long long)j[k].get<double>();
    if (j[k].is_string()) return atoll(j[k].get<std::string>().c_str());
    return def;
}

long long nowMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string dumpJ(const json& j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string stateDirOf(const AdminDeps& d) {
    std::string s = d.cfg ? d.cfg->db_path : std::string();
    size_t slash = s.find_last_of('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return s.substr(0, slash);
}

bool loadTaxonomy(const AdminDeps& d, pluginplatform::Taxonomy& tax, std::string& err) {
    std::string tx;
    if (!d.db || !d.db->pluginTaxonomyJson(tx)) {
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

bool loadProjectRow(const AdminDeps& d, long long project_id, json& row, std::string& err) {
    std::string out;
    bool found = false;
    if (!d.db->pluginIdeProjectGet(project_id, out, found)) {
        err = "读取项目失败";
        return false;
    }
    if (!found) {
        err = "项目不存在";
        return false;
    }
    row = json::parse(out, nullptr, false);
    if (!row.is_object()) {
        err = "项目数据损坏";
        return false;
    }
    return true;
}

bool saveSpec(const AdminDeps& d, long long project_id, const json& spec, std::string& err) {
    json row;
    if (!loadProjectRow(d, project_id, row, err)) return false;
    const json& p = spec.contains("plugin") && spec["plugin"].is_object() ? spec["plugin"]
                                                                          : json::object();
    std::string kind = jstr(spec, "kind", jstr(row, "kind", "agent"));
    std::string plugin_id = jstr(p, "id", jstr(row, "plugin_id"));
    std::string project_name = jstr(row, "project_name");
    if (project_name.empty()) project_name = jstr(p, "name", plugin_id);
    if (!d.db->pluginIdeProjectUpdate(project_id, kind, plugin_id, project_name, spec.dump(), err)) {
        if (err.empty()) err = "保存项目方案失败";
        return false;
    }
    return true;
}

void appendEvent(const AdminDeps& d, long long project_id, const std::string& actor,
                 const std::string& source, const std::string& kind, const std::string& title,
                 int step, const json& detail) {
    std::string out, err;
    d.db->pluginIdeEventAppend(project_id, actor, source, kind, title, step,
                               dumpJ(detail.is_object() ? detail : json::object()), "", out, err);
}

bool readFileBytes(const std::string& path, std::string& out) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) return false;
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        out.append(buf, n);
        if (out.size() > 32 * 1024 * 1024) {
            fclose(fp);
            return false;
        }
    }
    bool bad = ferror(fp) != 0;
    fclose(fp);
    return !bad;
}

bool writeFileBytes(const std::string& path, const std::string& data) {
    FILE* fp = fopen(path.c_str(), "wb");
    if (!fp) return false;
    size_t n = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), fp);
    return fclose(fp) == 0 && n == data.size();
}

bool copyFile(const std::string& src, const std::string& dst) {
    std::string data;
    if (!readFileBytes(src, data)) return false;
    return writeFileBytes(dst, data);
}

std::string readmeFromFiles(const std::vector<pluginide::File>& files, const std::string& kind,
                            const std::string& id) {
    std::string root;
    std::string target = "plugins/" + kind + "/" + id + "/README.md";
    for (const auto& f : files) {
        if (f.path.size() > target.size() &&
            f.path.compare(f.path.size() - target.size(), target.size(), target) == 0)
            return f.content;
        if (f.path.size() > 9 && f.path.compare(f.path.size() - 9, 9, "README.md") == 0 &&
            root.empty())
            root = f.content;
    }
    return root;
}

const char* kStagesOrder[] = {"generate", "skeleton", "develop", "verify", "compile",
                              "package",  "publish",  "deploy"};

bool knownStage(const std::string& s) {
    for (const char* x : kStagesOrder)
        if (s == x) return true;
    return false;
}

struct RunCtx {
    const AdminDeps& d;
    AdminActor actor;
    std::string actor_label;
    long long job_id = 0;
    long long project_id = 0;
    json opts = json::object();      // target/arch/publish/deploy_devids/...
    json stages_result = json::array();
    std::string current_stage;
    RunCtx(const AdminDeps& dd, const AdminActor& a, const std::string& l, long long jid,
           long long pid, const json& o, const json& st, const std::string& cs)
        : d(dd), actor(a), actor_label(l), job_id(jid), project_id(pid), opts(o),
          stages_result(st), current_stage(cs) {}
};

void writeJob(const RunCtx& c, const std::string& status, const std::string& stage,
              const json& result, const std::string& error, bool finished) {
    json res = result;
    res["stages"] = c.stages_result;
    std::string jerr;
    c.d.db->pluginIdeJobUpdate(c.job_id, status, stage,
                               dumpJ(res), error.substr(0, 4000),
                               finished ? nowMs() : 0, jerr);
}

struct StageRec {
    size_t idx = 0;
    explicit StageRec(size_t i = 0) : idx(i) {}
};

StageRec beginStage(RunCtx& c, const std::string& name) {
    json st;
    st["name"] = name;
    st["status"] = "running";
    st["started_ms"] = nowMs();
    st["finished_ms"] = 0;
    st["error"] = "";
    st["detail"] = json::object();
    c.stages_result.push_back(st);
    c.current_stage = name;
    return StageRec{c.stages_result.size() - 1};
}

void endStage(RunCtx& c, const StageRec& rec, const std::string& status, const json& detail,
              const std::string& error) {
    if (rec.idx >= c.stages_result.size()) return;
    json& st = c.stages_result[rec.idx];
    st["status"] = status;
    st["finished_ms"] = nowMs();
    st["detail"] = detail.is_object() ? detail : json::object();
    if (!error.empty()) st["error"] = error.substr(0, 2000);
}

bool failStage(RunCtx& c, const StageRec& rec, const std::string& error, const json& detail) {
    endStage(c, rec, "failed", detail, error);
    return false;
}

std::string actorAudit(const RunCtx& c) {
    return c.actor_label.empty() ? (c.actor.username.empty() ? std::string("system") : c.actor.username)
                                 : c.actor_label;
}

// 读取编译产物路径并加载
bool loadSoBytes(const AdminDeps& d, long long project_id, const json& spec,
                 const std::string& arch, std::string& so, std::string& err) {
    const json& p = spec.contains("plugin") && spec["plugin"].is_object() ? spec["plugin"]
                                                                          : json::object();
    std::string id = jstr(p, "id");
    std::string version = jstr(p, "version", "0.1.0");
    std::string path = buildDir(d, project_id, version, arch) + "/lib" + id + ".so";
    if (!readFileBytes(path, so) || so.empty()) {
        err = "缺少编译产物，请先执行 compile 阶段";
        return false;
    }
    return true;
}

} // namespace

std::string buildDir(const AdminDeps& d, long long project_id, const std::string& version,
                     const std::string& arch) {
    return stateDirOf(d) + "/ide_builds/" + std::to_string(project_id) + "/" + version + "/" + arch;
}

bool resolveStages(const json& req, const std::string& kind, const std::string& plugin_id,
                   std::vector<std::string>& out_stages, std::string& err) {
    (void)kind;
    (void)plugin_id;
    out_stages.clear();
    err.clear();
    if (req.contains("stages") && req["stages"].is_array() && !req["stages"].empty()) {
        if (req["stages"].size() > 12) {
            err = "stages 最多 12 项";
            return false;
        }
        std::set<std::string> seen;
        for (const auto& s : req["stages"]) {
            if (!s.is_string()) {
                err = "stages 每项必须是字符串";
                return false;
            }
            std::string name = trimStr(s.get<std::string>());
            if (!knownStage(name)) {
                err = "未知的流水线阶段: " + name;
                return false;
            }
            if (!seen.insert(name).second) continue;
            out_stages.push_back(name);
        }
        return !out_stages.empty();
    }
    out_stages = {"generate", "skeleton", "develop", "verify", "compile", "package"};
    if (jbool(req, "publish", false)) out_stages.push_back("publish");
    if (jbool(req, "deploy", false)) out_stages.push_back("deploy");
    return true;
}

bool start(const AdminDeps& d, const AdminActor& actor, const std::string& actor_label,
           long long project_id, const json& target_opts, const std::string& intent,
           const std::vector<std::string>& stages, const json& job_target_json, long long& job_id,
           std::string& err) {
    err.clear();
    if (!d.db) {
        err = "数据库未就绪";
        return false;
    }
    std::string intent_clamped = intent.size() > 4000 ? intent.substr(0, 4000) : intent;
    std::string stages_json = dumpJ(stages);
    long long id = 0;
    if (!d.db->pluginIdeJobCreate(project_id, actor.id, actor.username, dumpJ(job_target_json),
                                  intent_clamped, stages_json, id, err)) {
        if (err.empty()) err = "创建流水线作业失败";
        return false;
    }
    job_id = id;

    AdminDeps dd = d;
    AdminActor act = actor;
    std::string label = actor_label;
    json opts = target_opts;
    std::vector<std::string> st = stages;
    if (!d.spawn) {
        std::string jerr;
        d.db->pluginIdeJobUpdate(id, "failed", "", "{}", "后台作业不可用", nowMs(), jerr);
        err = "后台作业不可用";
        return false;
    }
    bool ok_spawn = d.spawn([dd, act, label, id, project_id, opts, intent_clamped, st]() {
        RunCtx c{dd, act, label, id, project_id, opts, json::array(), ""};
        writeJob(c, "running", "", json::object(), "", false);
        appendEvent(dd, project_id, label.empty() ? act.username : label, "backend",
                    "pipeline.start", "启动智能开发流水线", 0,
                    json{{"job_id", id}, {"stages", st}, {"intent", intent_clamped},
                         {"target", json{{"devid", jstr(opts, "devid")}, {"agent", jstr(opts, "agent")},
                                         {"model", jstr(opts, "model")}}}});

        std::string tax_err;
        pluginplatform::Taxonomy tax;
        if (!loadTaxonomy(dd, tax, tax_err)) {
            appendEvent(dd, project_id, act.username, "backend", "pipeline.done", "流水线失败", 4,
                        json{{"job_id", id}, {"status", "failed"}, {"error", tax_err}});
            writeJob(c, "failed", "", json::object(), tax_err, true);
            return;
        }
        json row;
        std::string row_err;
        if (!loadProjectRow(dd, project_id, row, row_err)) {
            appendEvent(dd, project_id, act.username, "backend", "pipeline.done", "流水线失败", 4,
                        json{{"job_id", id}, {"status", "failed"}, {"error", row_err}});
            writeJob(c, "failed", "", json::object(), row_err, true);
            return;
        }
        json spec = row.contains("spec") && row["spec"].is_object() ? row["spec"]
                                                                     : json::object();
        std::string intent = intent_clamped;
        int max_fix = (int)jint(opts, "max_fix", 2);
        if (max_fix < 0) max_fix = 0;
        if (max_fix > 5) max_fix = 5;
        std::string arch_req = jstr(opts, "arch");
        bool has_so = false;
        pluginidecompile::Result compiled;
        json publish_result = json::object();
        bool published_ok = false;

        auto aiTarget = [&]() {
            json t = json::object();
            if (!jstr(opts, "devid").empty()) t["devid"] = jstr(opts, "devid");
            if (!jstr(opts, "agent").empty()) t["agent"] = jstr(opts, "agent");
            if (!jstr(opts, "model").empty()) t["model"] = jstr(opts, "model");
            if (opts.contains("timeout_ms")) t["timeout_ms"] = opts["timeout_ms"];
            return t;
        };

        auto runStage = [&](const std::string& name, json& detail_out, std::string& serr) -> bool {
            serr.clear();
            detail_out = json::object();
            if (name == "generate") {
                bool need = !intent.empty() ||
                            !spec.contains("ops") || !spec["ops"].is_array() || spec["ops"].empty();
                if (!need) {
                    detail_out["skipped"] = true;
                    detail_out["reason"] = "已有方案且未提供新意图";
                    return true;
                }
                pluginideai::Input in;
                in.actor = act;
                in.actor_label = label;
                in.target = aiTarget();
                in.stage = "generate";
                in.mode = "generate";
                in.intent = intent.empty() ? std::string("生成完整可用的插件方案") : intent;
                in.kind_hint = jstr(opts, "kind_hint",
                                    jstr(spec, "kind", jstr(row, "kind", "agent")));
                in.plugin_id = jstr(row, "plugin_id");
                in.project_id = project_id;
                if (!in.kind_hint.empty() && !pluginrepo::validKind(in.kind_hint))
                    in.kind_hint = "agent";
                pluginideai::Output out;
                if (!pluginideai::call(dd, in, out)) {
                    serr = out.error.empty() ? "AI 生成方案失败" : out.error;
                    appendEvent(dd, project_id, act.username, "ai", "ai.generate",
                                "AI 生成方案失败", 1,
                                json{{"error", serr}, {"job_id", id}, {"prompt_id", out.prompt_id}});
                    return false;
                }
                spec = out.spec;
                std::string save_err;
                if (!saveSpec(dd, project_id, spec, save_err)) {
                    serr = save_err;
                    return false;
                }
                detail_out["summary"] = out.summary;
                detail_out["notes"] = out.notes;
                detail_out["model"] = out.model;
                detail_out["plugin_id"] = jstr(spec["plugin"], "id");
                detail_out["version"] = jstr(spec["plugin"], "version");
                detail_out["prompt_id"] = out.prompt_id;
                detail_out["prompt_version"] = out.prompt_version;
                appendEvent(dd, project_id, act.username, "ai", "ai.generate", "AI 生成方案", 1,
                            json{{"job_id", id}, {"summary", out.summary},
                                 {"plugin_id", jstr(spec["plugin"], "id")},
                                 {"version", jstr(spec["plugin"], "version")},
                                 {"model", out.model}, {"prompt_id", out.prompt_id},
                                 {"prompt_version", out.prompt_version}});
                appendEvent(dd, project_id, act.username, "ai", "project.update", "保存生成方案", 1,
                            json{{"job_id", id}, {"plugin_id", jstr(spec["plugin"], "id")}});
                return true;
            }

            // 以下阶段都要求已有可解析的 spec
            if (!spec.is_object() || !spec.contains("plugin") || spec["plugin"].is_object() == false ||
                !spec["plugin"].contains("id")) {
                serr = "项目还没有有效方案，请先执行 generate 阶段";
                return false;
            }
            auto normalizeCurrent = [&](json& norm, json& analysis, std::string& nerr) -> bool {
                if (!pluginide::normalizeSpec(spec, tax, norm, analysis, nerr)) {
                    serr = nerr.empty() ? "当前 spec 校验失败" : nerr;
                    return false;
                }
                return true;
            };

            if (name == "skeleton") {
                json norm, analysis;
                if (!normalizeCurrent(norm, analysis, serr)) return false;
                std::vector<pluginide::File> files;
                if (!pluginide::generateFiles(norm, analysis, files, serr)) {
                    if (serr.empty()) serr = "生成项目骨架失败";
                    return false;
                }
                std::string kind = jstr(norm, "kind", "agent");
                std::string id = jstr(norm["plugin"], "id");
                if (!norm.contains("source") || !norm["source"].is_string() ||
                    norm["source"].get<std::string>().empty()) {
                    std::string target = "plugins/" + kind + "/" + id + "/" + id + ".cpp";
                    std::string skeleton;
                    for (const auto& f : files) {
                        if (f.path.size() > target.size() &&
                            f.path.compare(f.path.size() - target.size(), target.size(), target) == 0) {
                            skeleton = f.content;
                            break;
                        }
                    }
                    if (skeleton.empty()) {
                        serr = "生成骨架缺少插件源码文件";
                        return false;
                    }
                    norm["source"] = skeleton;
                    json analysis2;
                    if (!pluginide::normalizeSpec(norm, tax, spec, analysis2, serr)) {
                        if (serr.empty()) serr = "骨架 spec 校验失败";
                        return false;
                    }
                    std::string save_err;
                    if (!saveSpec(dd, project_id, spec, save_err)) {
                        serr = save_err;
                        return false;
                    }
                }
                detail_out["files"] = (int)files.size();
                detail_out["has_source"] = spec.contains("source") && spec["source"].is_string() &&
                                           !spec["source"].get<std::string>().empty();
                appendEvent(dd, project_id, act.username, "backend", "ui.load_skeleton",
                            "生成项目骨架", 1,
                            json{{"job_id", id}, {"files", (int)files.size()}});
                return true;
            }

            if (name == "develop") {
                json norm, analysis;
                if (!normalizeCurrent(norm, analysis, serr)) return false;
                std::string src = norm.contains("source") && norm["source"].is_string()
                                      ? norm["source"].get<std::string>()
                                      : std::string();
                bool need = src.empty() || src.find("TODO") != std::string::npos ||
                            src.find("未实现") != std::string::npos;
                if (!need) {
                    detail_out["skipped"] = true;
                    detail_out["reason"] = "源码已实现";
                    return true;
                }
                if (src.empty()) {
                    std::vector<pluginide::File> files;
                    if (!pluginide::generateFiles(norm, analysis, files, serr)) return false;
                    std::string kind = jstr(norm, "kind", "agent");
                    std::string id = jstr(norm["plugin"], "id");
                    std::string target = "plugins/" + kind + "/" + id + "/" + id + ".cpp";
                    for (const auto& f : files) {
                        if (f.path.size() > target.size() &&
                            f.path.compare(f.path.size() - target.size(), target.size(), target) == 0) {
                            norm["source"] = f.content;
                            break;
                        }
                    }
                    json a2;
                    if (!pluginide::normalizeSpec(norm, tax, norm, a2, serr)) {
                        if (serr.empty()) serr = "骨架 spec 校验失败";
                        return false;
                    }
                }
                pluginideai::Input in;
                in.actor = act;
                in.actor_label = label;
                in.target = aiTarget();
                in.stage = "develop";
                in.mode = "develop";
                in.intent = intent.empty() ? std::string("按需求实现完整的插件源码，替换所有占位实现") : intent;
                in.kind_hint = jstr(spec, "kind", "agent");
                in.current = norm;
                in.plugin_id = jstr(norm["plugin"], "id");
                in.project_id = project_id;
                pluginideai::Output out;
                if (!pluginideai::call(dd, in, out)) {
                    serr = out.error.empty() ? "AI 开发实现失败" : out.error;
                    appendEvent(dd, project_id, act.username, "ai", "ai.develop",
                                "AI 实现源码失败", 2,
                                json{{"error", serr}, {"job_id", id}, {"prompt_id", out.prompt_id}});
                    return false;
                }
                spec = out.spec;
                std::string save_err;
                if (!saveSpec(dd, project_id, spec, save_err)) {
                    serr = save_err;
                    return false;
                }
                detail_out["summary"] = out.summary;
                detail_out["model"] = out.model;
                detail_out["source_bytes"] = (long long)jstr(spec, "source").size();
                detail_out["prompt_id"] = out.prompt_id;
                detail_out["prompt_version"] = out.prompt_version;
                appendEvent(dd, project_id, act.username, "ai", "ai.develop", "AI 实现插件源码", 2,
                            json{{"job_id", id}, {"summary", out.summary},
                                 {"source_bytes", (long long)jstr(spec, "source").size()},
                                 {"model", out.model}, {"prompt_id", out.prompt_id},
                                 {"prompt_version", out.prompt_version}});
                appendEvent(dd, project_id, act.username, "ai", "project.update", "保存实现源码", 2,
                            json{{"job_id", id}, {"source_bytes", (long long)jstr(spec, "source").size()}});
                return true;
            }

            if (name == "verify") {
                json norm, analysis;
                if (!normalizeCurrent(norm, analysis, serr)) return false;
                std::vector<pluginide::File> files;
                if (!pluginide::generateFiles(norm, analysis, files, serr)) {
                    if (serr.empty()) serr = "生成模板文件失败";
                    return false;
                }
                json issues;
                bool ok = false;
                pluginide::verifySpec(norm, analysis, files, issues, ok);
                detail_out["ok"] = ok;
                detail_out["issues"] = issues;
                json ai_issues = json::array();
                if (jbool(opts, "verify_ai", false)) {
                    pluginideai::Input in;
                    in.actor = act;
                    in.actor_label = label;
                    in.target = aiTarget();
                    in.stage = "verify";
                    in.mode = "verify";
                    in.intent = intent.empty() ? std::string("审查实现的完整性、安全性与界面一致性") : intent;
                    in.kind_hint = jstr(spec, "kind", "agent");
                    in.current = norm;
                    in.plugin_id = jstr(norm["plugin"], "id");
                    in.project_id = project_id;
                    pluginideai::Output out;
                    if (pluginideai::call(dd, in, out)) {
                        ai_issues = out.issues;
                    } else {
                        detail_out["ai_verify_error"] = out.error;
                    }
                }
                if (!ai_issues.empty()) detail_out["ai_issues"] = ai_issues;
                appendEvent(dd, project_id, act.username, "backend", "project.verify", "静态验证", 2,
                            json{{"job_id", id}, {"ok", ok}, {"issues", issues.size()}});
                if (!ok) {
                    std::string msg;
                    for (const auto& it : issues) {
                        if (!it.is_object() || jstr(it, "severity") != "error") continue;
                        if (!msg.empty()) msg += "；";
                        msg += jstr(it, "message");
                        if (msg.size() > 800) break;
                    }
                    serr = "静态验证失败：" + (msg.empty() ? std::string("存在错误") : msg);
                    return false;
                }
                return true;
            }

            if (name == "compile") {
                json norm, analysis;
                if (!normalizeCurrent(norm, analysis, serr)) return false;
                std::string src = norm.contains("source") && norm["source"].is_string()
                                      ? norm["source"].get<std::string>()
                                      : std::string();
                if (src.empty()) {
                    serr = "源码为空，请先执行 develop 阶段";
                    return false;
                }
                if (src.find("TODO") != std::string::npos ||
                    src.find("未实现") != std::string::npos) {
                    serr = "源码仍残留 TODO/未实现 占位，请先执行 develop 阶段";
                    return false;
                }
                std::string arch;
                std::string aerr;
                if (!pluginidecompile::resolveArch(arch_req, jstr(norm["plugin"], "arch", "all"), arch,
                                                   aerr)) {
                    serr = aerr;
                    return false;
                }
                int fixes = 0;
                pluginidecompile::Result res;
                std::string cerr;
                bool ok = pluginidecompile::compileAndSave(norm, src, arch, stateDirOf(dd),
                                                           project_id, res, cerr);
                while (!ok && fixes < max_fix) {
                    ++fixes;
                    pluginideai::Input in;
                    in.actor = act;
                    in.actor_label = label;
                    in.target = aiTarget();
                    in.stage = "compile_fix";
                    in.mode = "compile_fix";
                    in.intent = intent.empty() ? std::string("修复编译错误并保持功能与界面协议不变") : intent;
                    in.error = cerr;
                    in.kind_hint = jstr(spec, "kind", "agent");
                    in.current = norm;
                    in.plugin_id = jstr(norm["plugin"], "id");
                    in.project_id = project_id;
                    pluginideai::Output out;
                    bool fix_ok = pluginideai::call(dd, in, out);
                    appendEvent(dd, project_id, act.username, "ai", "ai.compile_fix",
                                "AI 修复编译错误 #" + std::to_string(fixes), 3,
                                json{{"job_id", id}, {"fix", fixes}, {"ok", fix_ok},
                                     {"error", fix_ok ? std::string() : out.error},
                                     {"prompt_id", out.prompt_id}});
                    if (!fix_ok) {
                        cerr = out.error.empty() ? "AI 修复调用失败" : out.error;
                        break;
                    }
                    spec = out.spec;
                    std::string save_err;
                    if (!saveSpec(dd, project_id, spec, save_err)) {
                        cerr = save_err;
                        break;
                    }
                    if (!pluginide::normalizeSpec(spec, tax, norm, analysis, cerr)) {
                        if (cerr.empty()) cerr = "修复后的 spec 校验失败";
                        continue;
                    }
                    std::vector<pluginide::File> files;
                    std::string ferr;
                    if (!pluginide::generateFiles(norm, analysis, files, ferr)) {
                        cerr = ferr.empty() ? "生成模板失败" : ferr;
                        continue;
                    }
                    json vissues;
                    bool vok = false;
                    pluginide::verifySpec(norm, analysis, files, vissues, vok);
                    if (!vok) {
                        std::string msg;
                        for (const auto& it : vissues) {
                            if (!it.is_object() || jstr(it, "severity") != "error") continue;
                            if (!msg.empty()) msg += "；";
                            msg += jstr(it, "message");
                            if (msg.size() > 800) break;
                        }
                        cerr = "修复后静态验证失败：" + (msg.empty() ? std::string("存在错误") : msg);
                        continue;
                    }
                    src = jstr(norm, "source");
                    res = pluginidecompile::Result();
                    cerr.clear();
                    ok = pluginidecompile::compileAndSave(norm, src, arch, stateDirOf(dd), project_id,
                                                          res, cerr);
                }
                if (!ok) {
                    serr = "编译失败" + (fixes > 0 ? "（已修复 " + std::to_string(fixes) + " 次）" : "") +
                           "：" + cerr;
                    appendEvent(dd, project_id, act.username, "backend", "project.compile",
                                "编译失败", 3,
                                json{{"job_id", id}, {"ok", false}, {"fixes", fixes},
                                     {"error", cerr}});
                    return false;
                }
                compiled = res;
                has_so = true;
                detail_out["ok"] = true;
                detail_out["arch"] = res.arch;
                detail_out["size"] = res.size;
                detail_out["sha256"] = res.sha256;
                detail_out["path"] = res.path;
                detail_out["elapsed_ms"] = res.elapsed_ms;
                detail_out["fixes"] = fixes;
                if (!res.output.empty()) detail_out["output"] = res.output;
                appendEvent(dd, project_id, act.username, "backend", "project.compile",
                            "编译插件动态库", 3,
                            json{{"job_id", id}, {"ok", true}, {"arch", res.arch},
                                 {"size", res.size}, {"sha256", res.sha256}, {"fixes", fixes},
                                 {"elapsed_ms", res.elapsed_ms}});
                return true;
            }

            if (name == "package") {
                json norm, analysis;
                if (!normalizeCurrent(norm, analysis, serr)) return false;
                std::vector<pluginide::File> files;
                if (!pluginide::generateFiles(norm, analysis, files, serr)) return false;
                std::string kind = jstr(norm, "kind", "agent");
                std::string id = jstr(norm["plugin"], "id");
                std::string version = jstr(norm["plugin"], "version", "0.1.0");
                std::string arch;
                if (!pluginidecompile::resolveArch(arch_req, jstr(norm["plugin"], "arch", "all"), arch,
                                                   serr))
                    return false;
                std::string so;
                if (!has_so) {
                    std::string lerr;
                    if (!loadSoBytes(dd, project_id, norm, arch, so, lerr)) {
                        serr = lerr;
                        return false;
                    }
                    compiled.so = so;
                    compiled.arch = arch;
                    compiled.sha256 = rtutil::sha256Hex(so);
                    compiled.size = (long long)so.size();
                    has_so = true;
                } else {
                    so = compiled.so;
                }
                json mf = norm["plugin"];
                mf["schema"] = 2;
                std::string readme = readmeFromFiles(files, kind, id);
                std::vector<pluginrepo::TarFile> tf;
                tf.emplace_back("plugin.json", dumpJ(mf) + "\n", 0644);
                tf.emplace_back("README.md", readme, 0644);
                tf.emplace_back("lib" + id + ".so", so, 0755);
                std::string targz, terr;
                if (!pluginrepo::tarGz(tf, targz, terr)) {
                    serr = terr.empty() ? "打包失败" : terr;
                    return false;
                }
                std::string dir = buildDir(dd, project_id, version, arch);
                if (!rtfs::mkdirs(dir, 0755)) {
                    serr = "无法创建构建产物目录";
                    return false;
                }
                std::string filename = id + "-" + version + "-" + arch + ".tar.gz";
                std::string path = dir + "/" + filename;
                if (!writeFileBytes(path, targz)) {
                    serr = "保存插件包失败";
                    return false;
                }
                std::string sha = rtutil::sha256Hex(targz);
                detail_out["ok"] = true;
                detail_out["path"] = path;
                detail_out["file"] = filename;
                detail_out["sha256"] = sha;
                detail_out["size"] = (long long)targz.size();
                detail_out["arch"] = arch;
                detail_out["version"] = version;
                detail_out["so_sha256"] = compiled.sha256;
                appendEvent(dd, project_id, act.username, "backend", "project.package",
                            "打包插件包", 3,
                            json{{"job_id", id}, {"file", filename}, {"sha256", sha},
                                 {"size", (long long)targz.size()}, {"arch", arch}});
                return true;
            }

            if (name == "publish") {
                if (!(actorPermAllowed(act, "plugin.write") || actorPermAllowed(act, "plugin.publish"))) {
                    serr = "缺少 plugin.publish / plugin.write 权限，不能发布插件";
                    return false;
                }
                if (!dd.cfg || dd.cfg->file_dir.empty()) {
                    serr = "relay 未配置文件仓库（file_dir），不能发布";
                    return false;
                }
                json norm, analysis;
                if (!normalizeCurrent(norm, analysis, serr)) return false;
                std::string kind = jstr(norm, "kind", "agent");
                std::string plugin_id = jstr(norm["plugin"], "id");
                std::string version = jstr(norm["plugin"], "version", "0.1.0");
                std::string arch;
                if (!pluginidecompile::resolveArch(arch_req, jstr(norm["plugin"], "arch", "all"), arch,
                                                   serr))
                    return false;
                std::string so;
                if (has_so) {
                    so = compiled.so;
                } else {
                    std::string lerr;
                    if (!loadSoBytes(dd, project_id, norm, arch, so, lerr)) {
                        serr = lerr;
                        return false;
                    }
                }
                std::vector<pluginide::File> files;
                if (!pluginide::generateFiles(norm, analysis, files, serr)) return false;
                std::string readme = readmeFromFiles(files, kind, plugin_id);
                json mf = norm["plugin"];
                mf["schema"] = 2;
                std::string pub_override = jstr(opts, "publisher");
                if (!pub_override.empty()) mf["publisher"] = pub_override;
                std::string chg_override = jstr(opts, "changelog");
                if (!chg_override.empty()) mf["changelog"] = chg_override;
                if (!mf.contains("changelog") || !mf["changelog"].is_string() ||
                    mf["changelog"].get<std::string>().empty())
                    mf["changelog"] = "首个版本：由插件 IDE 流水线自动开发发布";
                std::string incoming_rel = "plugins/_incoming/" + kind + "/" +
                                           AdminDb::randomHex(8);
                std::string incoming_abs;
                if (!adminRepoPath(dd.cfg->file_dir, incoming_rel, incoming_abs) ||
                    !rtfs::mkdirs(incoming_abs, 0700)) {
                    serr = "无法创建发布暂存目录";
                    return false;
                }
                if (!writeFileBytes(incoming_abs + "/lib" + plugin_id + ".so", so)) {
                    serr = "写入发布包失败";
                    return false;
                }
                json creq;
                creq["kind"] = kind;
                creq["id"] = plugin_id;
                creq["version"] = version;
                creq["arch"] = arch;
                creq["dir"] = incoming_rel;
                creq["name"] = "lib" + plugin_id + ".so";
                creq["label"] = jstr(norm["plugin"], "name", plugin_id);
                creq["description"] = jstr(norm["plugin"], "description");
                creq["changelog"] = mf["changelog"];
                creq["doc"] = readme;
                creq["meta"] = mf;
                json cresp;
                int cstatus = 200;
                std::string cerr;
                std::string who = act.username.empty() ? std::string("plugin-ide") : act.username;
                AdminActor actor_copy = act;
                bool cok = pluginpublish::commitCore(dd, actor_copy, creq, cresp, cstatus, cerr);
                if (!cok) {
                    std::string msg = cerr;
                    if (cresp.is_object() && cresp.contains("error") && cresp["error"].is_string())
                        msg = cresp["error"].get<std::string>();
                    serr = "发布失败：" + (msg.empty() ? std::string("commit 失败") : msg);
                    appendEvent(dd, project_id, who, "backend", "project.publish", "发布插件失败", 4,
                                json{{"job_id", id}, {"version", version}, {"arch", arch},
                                     {"error", serr}});
                    return false;
                }
                publish_result = cresp;
                published_ok = true;
                detail_out = cresp;
                detail_out["version"] = version;
                detail_out["arch"] = arch;
                detail_out["job_id"] = id;
                std::string state = jstr(cresp, "state");
                appendEvent(dd, project_id, who, "backend", "project.publish", "发布插件到仓库", 4,
                            json{{"job_id", id}, {"version", version}, {"arch", arch},
                                 {"state", state}, {"plugin_id", plugin_id}});
                return true;
            }

            if (name == "deploy") {
                if (!actorPermAllowed(act, "plugin.write")) {
                    serr = "缺少 plugin.write 权限，不能部署插件";
                    return false;
                }
                std::string kind = jstr(spec, "kind", "agent");
                std::string plugin_id = jstr(spec["plugin"], "id");
                std::string version = jstr(spec["plugin"], "version", "0.1.0");
                std::string arch;
                if (!pluginidecompile::resolveArch(arch_req, jstr(spec["plugin"], "arch", "all"), arch,
                                                   serr))
                    return false;
                json devids = json::array();
                if (opts.contains("deploy_devids") && opts["deploy_devids"].is_array())
                    devids = opts["deploy_devids"];
                else if (!jstr(opts, "devid").empty())
                    devids.push_back(jstr(opts, "devid"));
                if (devids.empty()) {
                    serr = "未指定部署设备（deploy_devids 为空）";
                    return false;
                }
                json dreq;
                dreq["action"] = "install";
                dreq["kind"] = kind;
                dreq["id"] = plugin_id;
                dreq["version"] = version;
                dreq["arch"] = arch;
                dreq["devids"] = devids;
                json dresp;
                int dstatus = 200;
                std::string derr;
                AdminActor actor_copy = act;
                bool dok = pluginpublish::deployCore(dd, actor_copy, dreq, dresp, dstatus, derr);
                if (!dok) {
                    std::string msg = derr;
                    if (dresp.is_object() && dresp.contains("error") && dresp["error"].is_string())
                        msg = dresp["error"].get<std::string>();
                    serr = "部署失败：" + (msg.empty() ? std::string("deploy 失败") : msg);
                    appendEvent(dd, project_id, act.username, "backend", "project.deploy",
                                "部署插件失败", 4,
                                json{{"job_id", id}, {"version", version}, {"arch", arch},
                                     {"error", serr}});
                    return false;
                }
                detail_out = dresp.is_object() && dresp.contains("data") && dresp["data"].is_object()
                                 ? dresp["data"]
                                 : json::object();
                detail_out["version"] = version;
                detail_out["arch"] = arch;
                detail_out["job_id"] = id;
                appendEvent(dd, project_id, act.username, "backend", "project.deploy",
                            "部署插件到设备", 4,
                            json{{"job_id", id}, {"version", version}, {"arch", arch},
                                 {"batch_id", detail_out.value("batch_id", std::string())},
                                 {"created", detail_out.value("created", 0)}});
                return true;
            }
            serr = "未知阶段: " + name;
            return false;
        };

        std::string last_error;
        for (const auto& name : st) {
            StageRec rec = beginStage(c, name);
            writeJob(c, "running", name, json::object(), "", false);
            json detail;
            std::string serr;
            bool ok = runStage(name, detail, serr);
            if (!ok) {
                failStage(c, rec, serr, detail);
                last_error = name + ": " + serr;
                writeJob(c, "failed", name, json::object(), last_error, true);
                appendEvent(dd, project_id, act.username, "backend", "pipeline.done",
                            "流水线失败", 4,
                            json{{"job_id", id}, {"status", "failed"}, {"stage", name},
                                 {"error", serr}});
                return;
            }
            endStage(c, rec, "succeeded", detail, "");
        }
        json summary;
        summary["job_id"] = id;
        if (has_so) {
            summary["compile"] = json{{"arch", compiled.arch}, {"size", compiled.size},
                                      {"sha256", compiled.sha256}, {"path", compiled.path}};
        }
        if (published_ok) summary["publish"] = publish_result;
        writeJob(c, "succeeded", "", summary, "", true);
        appendEvent(dd, project_id, act.username, "backend", "pipeline.done", "流水线完成", 4,
                    json{{"job_id", id}, {"status", "succeeded"}, {"stages", (int)st.size()}});
    });
    if (!ok_spawn) {
        std::string jerr;
        d.db->pluginIdeJobUpdate(id, "failed", "", "{}", "后台作业繁忙", nowMs(), jerr);
        err = "后台作业繁忙，请稍后再试";
        return false;
    }
    return true;
}

} // namespace pluginidepipeline

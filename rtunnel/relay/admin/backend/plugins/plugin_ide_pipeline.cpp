// 插件 IDE 流水线：SQLite 驱动阶段，设备任务不占用 relay worker。
#include "plugins/plugin_ide_pipeline.hpp"

#include "ai/ai_internal.hpp"
#include "core/admin_db.hpp"
#include "device/plugin_perm.hpp"
#include "common/logging.hpp"
#include "core/hash_util.hpp"
#include "agent/ota_pkg.hpp"
#include "common/gzip_util.hpp"
#include "plugins/plugin_ide.hpp"
#include "plugins/plugin_ide_ai.hpp"
#include "plugins/plugin_ide_compile.hpp"
#include "plugins/plugin_ide_history.hpp"
#include "plugins/plugin_ide_mode.hpp"
#include "plugins/plugin_ide_prompts.hpp"
#include "plugins/plugin_ide_evaluation.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_publish.hpp"
#include "plugins/plugin_repo.hpp"
#include "common/fs_util.hpp"
#include "common/sha256.hpp"

#include "cpputil/json.hpp"

#include <algorithm>
#include <chrono>
#include <future>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <mutex>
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
    if (!d.db->pluginIdeProjectUpdate(project_id, kind, plugin_id, project_name, spec.dump(), err, true)) {
        if (err.empty()) err = "保存项目方案失败";
        return false;
    }
    return true;
}

void appendEvent(const AdminDeps& d, long long project_id, const std::string& actor,
                 const std::string& source, const std::string& kind, const std::string& title,
                 int step, const json& detail, const json* snapshot = nullptr) {
    std::string out, err;
    if (!d.db->pluginIdeEventAppend(project_id, actor, source, kind, title, step,
                                   dumpJ(detail.is_object() ? detail : json::object()),
                                   snapshot ? dumpJ(*snapshot) : "", out, err)) {
        logf_w_("[ide-pipeline] project %lld event %s: %s", project_id, kind.c_str(), err.c_str());
    }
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
    long long job_id;
    long long project_id;
    json stages_result;
};

bool writeJob(const RunCtx& c, const std::string& status, const std::string& stage,
              const json& state, const std::string& error, bool finished, json progress = json::object()) {
    json res{{"stages", c.stages_result}};
    if (finished) {
        res["job_id"] = c.job_id;
        if (state.contains("prompt_snapshots") && state["prompt_snapshots"].is_object())
            res["prompt_snapshots"] = state["prompt_snapshots"];
        for (const auto& rec : c.stages_result) {
            const std::string name = jstr(rec, "name");
            if ((name == "compile" || name == "publish") && jstr(rec, "status") == "succeeded")
                res[name] = rec.at("detail");
        }
    }
    progress["stage"] = stage;
    progress["status"] = status;
    progress["stage_count"] = state.value("stages", json::array()).size();
    progress["stage_index"] = jint(state, "stage_index");
    if (!c.stages_result.empty()) {
        const json& current = c.stages_result.back();
        progress["stage_status"] = jstr(current, "status");
        progress["stage_started_ms"] = jint(current, "started_ms");
    }
    const long long now = nowMs();
    std::string err;
    if (c.d.db->pluginIdeJobProgress(c.job_id, status, stage, dumpJ(res), error.substr(0, 4000),
                                    finished ? now : 0, dumpJ(progress), now,
                                    dumpJ(finished ? json::object() : state), err)) return true;
    logf_w_("[ide] cannot persist job %lld: %s", c.job_id, err.c_str());
    return false;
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

bool readArtifact(const AdminDeps& d, const json& job, std::string& filename,
                  std::string& sha256, std::string& bytes, std::string& err, bool for_evaluation) {
    const auto status = jstr(job, "status");
    if (status != "succeeded" && !(job.at("target").contains("evaluation") &&
        jstr(job, "stage") == "evaluation" && (status == "failed" || (for_evaluation && status == "running")))) return false;
    for (const auto& rec : job.at("stages")) {
        if (jstr(rec, "name") != "package" || jstr(rec, "status") != "succeeded") continue;
        const auto& detail = rec.at("detail");
        filename = jstr(detail, "file");
        sha256 = jstr(detail, "sha256");
        const std::string path = buildDir(d, jint(job, "project_id"), jstr(detail, "version"),
                                          jstr(detail, "arch")) + "/jobs/" +
                                 std::to_string(jint(job, "id")) + "/" + filename;
        if (path != jstr(detail, "path") || !readFileBytes(path, bytes)) return false;
        if ((long long)bytes.size() == jint(detail, "size") && rtutil::sha256Hex(bytes) == sha256)
            return true;
        err = "制品与作业打包记录不一致";
        return false;
    }
    return false;
}

bool publishFeedbackArtifact(const AdminDeps& d, const AdminActor& actor, const json& job,
                             const std::string& verification, const std::string& changelog,
                             json& result, int& status, std::string& err) {
    status = 409;
    const auto feedback = job.at("target").value("feedback", json::object());
    if (feedback.empty() || jstr(job, "status") != "succeeded") {
        err = "只能提交已通过流水线的反馈迭代候选包";
        return false;
    }
    std::string filename, hash, bytes;
    if (!readArtifact(d, job, filename, hash, bytes, err)) {
        if (err.empty()) err = "反馈迭代没有可用候选包";
        return false;
    }
    static std::mutex feedback_publish_mu;
    std::lock_guard<std::mutex> lock(feedback_publish_mu);
    const auto kind = jstr(feedback, "kind"), id = jstr(feedback, "plugin_id"), version = jstr(feedback, "fix_version");
    json reviews;
    if (!d.db->pluginIdeFeedbackReview(kind, id, jint(feedback, "review_id"), reviews)) {
        status = 500;
        err = "无法读取原反馈";
        return false;
    }
    if (jint(reviews, "updated_ms") != jint(feedback, "updated_ms")) {
        err = "原评论已变更或隐藏，请对当前反馈重新确认";
        return false;
    }
    std::string review_json;
    if (!d.db->pluginReviewsList(kind, id, 1, 1, false, actor.id, review_json, jint(feedback, "review_id"))) {
        status = 500;
        err = "无法读取反馈修复状态";
        return false;
    }
    const auto review_data = json::parse(review_json, nullptr, false);
    const auto items = review_data.value("items", json::array());
    if (items.empty() || jint(items.front(), "updated_ms") != jint(feedback, "updated_ms")) {
        err = "原评论已变更，请重新确认";
        return false;
    }
    const auto iteration = items.front().value("iteration", json::object());
    if (jint(iteration, "job_id") != jint(job, "id") || jstr(iteration, "release_state") == "pending" ||
        iteration.contains("fixed_version")) {
        err = "只能提交该反馈的最新候选包，且未提交审核或发布";
        return false;
    }
    json package;
    for (const auto& rec : job.at("stages"))
        if (jstr(rec, "name") == "package") package = rec.at("detail");
    const auto arch = jstr(package, "arch"), name = "lib" + id + ".so";
    std::string incoming = "plugins/_incoming/" + kind + "/" + AdminDb::randomHex(8), dir;
    if (!d.cfg || d.cfg->file_dir.empty() || !adminRepoPath(d.cfg->file_dir, incoming, dir) || !rtfs::mkdirs(dir, 0700)) {
        status = 500;
        err = "无法创建发布暂存目录";
        return false;
    }
    struct Cleanup { std::string path; ~Cleanup() { rtfs::removeTree(path); } } cleanup{dir};
    std::string tar, meta_text, doc, so;
    if (!gzipDecompress(bytes.data(), bytes.size(), tar, 40 * 1024 * 1024) || !rtopkg::isTar(tar) ||
        !rtopkg::extract(tar, dir, err) || !readFileBytes(dir + "/plugin.json", meta_text) ||
        !readFileBytes(dir + "/README.md", doc) || !readFileBytes(dir + "/" + name, so) ||
        rtutil::sha256Hex(so) != jstr(package, "so_sha256")) {
        err = "候选制品解包或校验失败";
        return false;
    }
    json meta = json::parse(meta_text, nullptr, false);
    if (!meta.is_object() || jstr(meta, "version") != version || jstr(meta, "id") != id) {
        err = "候选制品与反馈版本不一致";
        return false;
    }
    const json req{{"kind", kind}, {"id", id}, {"version", version}, {"arch", arch},
                   {"dir", incoming}, {"name", name}, {"doc", doc}, {"meta", meta},
                   {"label", jstr(meta, "name", id)}, {"description", jstr(meta, "description")},
                   {"changelog", changelog}};
    return pluginpublish::commitCore(d, actor, req, result, status, err, jint(job, "project_id"),
                                    jint(job, "id"), verification);
}

bool resolveStages(const json& req, const std::string& kind, const std::string& plugin_id,
                   std::vector<std::string>& out_stages, std::string& err) {
    (void)kind;
    (void)plugin_id;
    out_stages.clear();
    err.clear();
    if (jbool(req, "revise", false)) {
        if (req.contains("stages") || jbool(req, "publish", false) || jbool(req, "deploy", false)) {
            err = "续开发只执行开发、验证、编译与打包，请检查产物后单独发布或部署";
            return false;
        }
        out_stages = {"develop", "verify", "compile", "package"};
        return true;
    }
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
           long long& project_id, const json& target_opts, const std::string& intent,
           const std::vector<std::string>& stages, const json& job_target_json, long long& job_id,
           std::string& err, const json& prompt_snapshots) {
    err.clear();
    if (!d.db) {
        err = "数据库未就绪";
        return false;
    }
    json norm_opts = target_opts.is_object() ? target_opts : json::object();
    pluginidemode::migrate(norm_opts);
    json state{{"stage_index", 0}, {"target_opts", norm_opts}, {"stages", stages},
               {"nonce", AdminDb::randomHex(16)}, {"actor_label", actor_label},
               {"actor", json{{"id", actor.id}, {"username", actor.username}, {"role", actor.role},
                               {"token_id", actor.token_id}, {"super", actor.super}, {"perms", actor.perms},
                               {"devices", actor.devices}, {"all_devices", actor.all_devices},
                               {"global_scope", actor.global_scope}, {"tenant_id", actor.tenant_id},
                               {"is_client", actor.is_client}, {"client_id", actor.client_id}}},
               {"stages_result", json::array()}, {"calls", json::array()}, {"compiles", json::array()}};
    if (!prompt_snapshots.empty()) state["prompt_snapshots"] = prompt_snapshots;
    long long id = 0;
    if (!d.db->pluginIdeJobCreate(project_id, actor.id, actor.username, dumpJ(job_target_json),
                                  intent, dumpJ(stages), dumpJ(state), id, err)) return false;
    json detail{{"job_id", id}, {"stages", stages}, {"revise", jbool(norm_opts, "revise", false)},
                {"mode", jstr(norm_opts, "mode")}, {"permission_mode", jstr(norm_opts, "permission_mode")}};
    if (job_target_json.contains("evaluation")) detail["evaluation"] = job_target_json.at("evaluation");
    if (norm_opts.contains("feedback")) detail["feedback"] = norm_opts.at("feedback");
    appendEvent(d, project_id, actor_label.empty() ? actor.username : actor_label,
                "backend", "pipeline.start", "排队智能开发流水线", 0, detail);
    const json feedback = norm_opts.value("feedback", json::object());
    const long long review_id = jint(feedback, "review_id");
    if (review_id > 0) {
        std::string event_err;
        if (!d.db->pluginFeedbackEventAdd(review_id, id, "iteration.started", actor.id,
                                          json{{"job_id", id}, {"project_id", project_id},
                                               {"fix_version", jstr(feedback, "fix_version")},
                                               {"base_version", jstr(feedback, "base_version")}}, event_err))
            logf_w_("[ide-pipeline] feedback event iteration.started: %s", event_err.c_str());
    }
    job_id = id;
    return true;
}

namespace {

struct PendingDeviceCall {};

json executeStage(const AdminDeps& dd, const AdminActor& act, const json& job,
                  json state, const json& row, const std::string& name) {
    const long long id = jint(job, "id");
    const long long project_id = jint(job, "project_id");
    json opts = state.contains("target_opts") && state["target_opts"].is_object()
                    ? state["target_opts"] : json::object();
    pluginidemode::migrate(opts);
    state["target_opts"] = opts;
    const std::string label = jstr(state, "actor_label", act.username);
    const std::string intent = jstr(job, "intent");
    const int max_fix = (int)std::max(0LL, std::min(5LL, jint(opts, "max_fix", 2)));
    const std::string arch_req = jstr(opts, "arch");
    json spec = row.value("spec", json::object());
    pluginplatform::Taxonomy tax;
    std::string err;
    if (!loadTaxonomy(dd, tax, err)) return json{{"error", err}};

    auto aiTarget = [&]() {
        return json{{"devid", jstr(opts, "devid")}, {"agent", jstr(opts, "agent")},
                    {"model", jstr(opts, "model")}, {"mode", jstr(opts, "mode")},
                    {"permission_mode", jstr(opts, "permission_mode")},
                    {"timeout_ms", jint(opts, "timeout_ms", 1800000)}};
    };
    size_t call_index = 0, compile_index = 0;
    auto& calls = state["calls"];
    auto& compiles = state["compiles"];
    const bool blind = job.at("target").contains("evaluation");
    const json feedback = opts.value("feedback", json::object());
    const bool from_feedback = !feedback.empty();
    json feedback_context = feedback.value("context", json::object());
    const long long conversation_message_id = jint(opts, "conversation_message_id");
    const std::string devid = jstr(opts, "devid"), agent = jstr(opts, "agent");
    auto appendConversation = [&](const std::string& role, const std::string& source, const std::string& kind,
                                  const std::string& text, const json& meta) {
        if (project_id <= 0 || text.empty()) return;
        std::string msg, msg_err;
        dd.db->pluginIdeMessageAppend(project_id, act.id, role, source, kind, text, meta, nullptr, msg, msg_err);
    };
    if ((name == "generate" || name == "develop") && conversation_message_id <= 0 &&
        !jbool(state, (name + "_conversation_user").c_str())) {
        json meta{{"job_id", id}, {"stage", name}, {"agent", agent}, {"session_status", "pending"}};
        appendConversation("user", "pipeline", from_feedback ? "feedback" : "pipeline",
                           intent.empty() ? std::string("继续执行插件开发") : intent, meta);
        state[name + "_conversation_user"] = true;
    }
    auto recordFeedbackEvent = [&](const std::string& type, const json& detail) {
        if (!from_feedback) return;
        const long long review_id = jint(feedback, "review_id");
        if (review_id <= 0) return;
        std::string event_err;
        if (!dd.db->pluginFeedbackEventAdd(review_id, id, type, act.id, detail, event_err))
            logf_w_("[ide-pipeline] feedback event %s: %s", type.c_str(), event_err.c_str());
    };
    if (from_feedback && feedback_context.empty()) feedback_context = json::object();
    const bool track_session = !blind && (name == "generate" || name == "develop") &&
                               (agent == "deepseek" || agent == "codebuddy" || agent == "kimi");
    std::string session, session_status;
    auto saveSession = [&]() {
        if (session.empty() || dd.db->pluginIdeSessionSet(project_id, act.id, act.token_id, devid, agent, session)) return true;
        err = "保存编程会话关联失败";
        return false;
    };
    auto complete = [&](pluginideai::Input& in, pluginideai::Output& out) {
        in.blind = blind;
        if (!blind && !from_feedback && conversation_message_id > 0 &&
            (name == "generate" || name == "develop")) {
            if (!state.contains("conversation_vision")) {
                json evidence;
                if (!pluginideai::analyzeConversationImages(dd, act, project_id, conversation_message_id,
                                                            intent, evidence, out.error)) return false;
                state["conversation_vision"] = evidence;
                if (evidence.is_object())
                    appendConversation("system", "pipeline", "vision", "已分析本轮截图",
                                       json{{"job_id", id}, {"vision", evidence}});
            }
            if (state["conversation_vision"].is_object())
                in.feedback_context["conversation_vision"] = state["conversation_vision"];
        }
        if (blind) {
            const auto snap = state.value("prompt_snapshots", json::object()).value(in.stage, json::object());
            in.prompt_snapshot.id = jint(snap, "id");
            in.prompt_snapshot.version = (int)jint(snap, "version");
            in.prompt_snapshot.stage = jstr(snap, "stage");
            in.prompt_snapshot.name = jstr(snap, "name");
            in.prompt_snapshot.content = jstr(snap, "content");
        }
        if (track_session && (name == "develop" || !calls.empty()) &&
            !dd.db->pluginIdeSessionGet(project_id, act.id, act.token_id, devid, agent, session)) {
            out.error = "读取项目编程会话失败";
            return false;
        }
        in.device_complete = [&](const json& messages, int timeout, json& doc, std::string& error) {
            if (call_index < calls.size()) {
                const auto& result = calls.at(call_index++);
                error = jstr(result, "error");
                if (!error.empty()) return false;
                doc = result.at("doc");
                if (track_session) {
                    session = jstr(result, "session_id");
                    if (session_status.empty() || jstr(result, "session_status") == "fallback")
                        session_status = jstr(result, "session_status");
                }
                return true;
            }
            state["remote"] = json{{"request_id", jstr(state, "nonce") + "-" +
                                                      std::to_string(jint(state, "stage_index")) + "-" +
                                                      std::to_string(call_index)},
                                   {"params", json{{"prompt", aiCliPrompt(messages)},
                                                   {"agent", jstr(opts, "agent")},
                                                   {"model", jstr(opts, "model")},
                                                   {"mode", jstr(opts, "mode")},
                                                   {"permission_mode", jstr(opts, "permission_mode")},
                                                   {"timeout_ms", timeout}}},
                                   {"submit_until", nowMs() + 120000}};
            if (track_session && !session.empty()) state["remote"]["params"]["session_id"] = session;
            throw PendingDeviceCall{};
        };
        return pluginideai::call(dd, in, out);
    };
    auto compile = [&](const json& norm, const std::string& src, const std::string& arch,
                       pluginidecompile::Result& res, std::string& error) {
        if (compile_index < compiles.size()) {
            error = jstr(compiles.at(compile_index++), "error");
            return false;
        }
        ++compile_index;
        if (pluginidecompile::compileAndSave(norm, src, arch, stateDirOf(dd), project_id, res, error))
            return true;
        compiles.push_back(json{{"error", error}});
        return false;
    };

    auto runStage = [&](const std::string& name, json& detail_out, std::string& serr) -> bool {
        serr.clear();
        detail_out = json::object();
        if (blind && (name == "publish" || name == "deploy")) {
            serr = "评测作业不能发布或部署";
            return false;
        }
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
            if (!complete(in, out)) {
                serr = out.error.empty() ? "AI 生成方案失败" : out.error;
                appendEvent(dd, project_id, act.username, "ai", "ai.generate",
                            "AI 生成方案失败", 1,
                            json{{"error", serr}, {"job_id", id}, {"prompt_id", out.prompt_id}});
                return false;
            }
            if (!saveSession()) { serr = err; return false; }
            if (!blind) detail_out["session_status"] = track_session ? session_status : "unsupported";
            detail_out["session_status"] = track_session ? (session_status.empty() ? "new" : session_status) : "unsupported";
            appendConversation("assistant", "pipeline", "result", out.summary.empty() ? std::string("智能开发阶段完成") : out.summary, json{{"job_id", id}, {"stage", name}, {"session_status", detail_out["session_status"]}, {"prompt_id", out.prompt_id}});
            if (track_session && (session_status == "resumed" || session_status == "fallback"))
                recordFeedbackEvent(std::string("session.") + session_status,
                                    json{{"job_id", id}, {"project_id", project_id}, {"agent", agent}});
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
                        json{{"job_id", id}, {"plugin_id", jstr(spec["plugin"], "id")}}, &spec);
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
                        "生成项目骨架", 4,
                        json{{"job_id", id}, {"files", (int)files.size()}}, &spec);
            return true;
        }

        if (name == "develop") {
            json norm, analysis;
            if (!normalizeCurrent(norm, analysis, serr)) return false;
            std::string src = norm.contains("source") && norm["source"].is_string()
                                  ? norm["source"].get<std::string>()
                                  : std::string();
            const bool revise = jbool(opts, "revise", false);
            if (from_feedback && rtutil::sha256Hex(spec.dump()) != jstr(feedback, "spec_sha256")) {
                serr = "项目基线已变更，未应用反馈；请重新确认基线";
                return false;
            }
            if (revise && src.empty()) {
                serr = "已保存的源码为空，无法续开发";
                return false;
            }
            bool need = revise || src.empty() || src.find("TODO") != std::string::npos ||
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
            in.revise = revise;
            in.intent = intent.empty() ? std::string("按需求实现完整的插件源码，替换所有占位实现") : intent;
            if (from_feedback)
                in.intent = "本轮仅按维护者确认的需求修改；以 current_spec 为准，原会话中较旧的源码只作历史参考。"
                            "版本由平台更新。只返回 JSON，不执行工具或写入工作目录。\n" + in.intent;
            in.kind_hint = jstr(spec, "kind", "agent");
            // 评论正文保存在项目会话中；设备编程 Agent 只接收维护者意图和已确认的结构化证据，避免把未经信任的评论原文当作指令。
            json agent_feedback_context = feedback_context;
            if (from_feedback) agent_feedback_context.erase("review_text");
            in.feedback_context = std::move(agent_feedback_context);
            in.current = norm;
            in.plugin_id = jstr(norm["plugin"], "id");
            in.project_id = project_id;
            pluginideai::Output out;
            if (!complete(in, out)) {
                serr = out.error.empty() ? "AI 开发实现失败" : out.error;
                appendEvent(dd, project_id, act.username, "ai", "ai.develop",
                            "AI 实现源码失败", 2,
                            json{{"error", serr}, {"job_id", id}, {"prompt_id", out.prompt_id}});
                return false;
            }
            if (from_feedback) {
                out.spec["plugin"]["version"] = jstr(feedback, "fix_version");
                detail_out["changes"] = pluginide::diffJson(spec, out.spec);
            }
            if (!saveSession()) { serr = err; return false; }
            if (!blind) detail_out["session_status"] = track_session ? session_status : "unsupported";
            detail_out["session_status"] = track_session ? (session_status.empty() ? "new" : session_status) : "unsupported";
            appendConversation("assistant", "pipeline", "result", out.summary.empty() ? std::string("智能开发阶段完成") : out.summary, json{{"job_id", id}, {"stage", name}, {"session_status", detail_out["session_status"]}, {"prompt_id", out.prompt_id}});
            if (track_session && (session_status == "resumed" || session_status == "fallback"))
                recordFeedbackEvent(std::string("session.") + session_status,
                                    json{{"job_id", id}, {"project_id", project_id}, {"agent", agent}});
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
            appendEvent(dd, project_id, act.username, "ai", "project.update",
                        revise ? "保存续开发源码" : "保存实现源码", 4,
                        json{{"job_id", id}, {"source_bytes", (long long)jstr(spec, "source").size()}}, &spec);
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
                if (complete(in, out)) {
                    detail_out["ai_reviewed"] = true;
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
            bool ok = compile(norm, src, arch, res, cerr);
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
                bool fix_ok = complete(in, out);
                appendEvent(dd, project_id, act.username, "ai", "ai.compile_fix",
                            "AI 修复编译错误 #" + std::to_string(fixes), 3,
                            json{{"job_id", id}, {"fix", fixes}, {"ok", fix_ok},
                                 {"error", fix_ok ? std::string() : out.error},
                                 {"prompt_id", out.prompt_id}});
                if (!fix_ok) {
                    cerr = out.error.empty() ? "AI 修复调用失败" : out.error;
                    break;
                }
                if (jbool(opts, "revise", false)) {
                    spec = norm;
                    spec["source"] = out.spec["source"];
                } else {
                    spec = out.spec;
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
                ok = compile(norm, src, arch, res, cerr);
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
            if (fixes > 0 && !saveSpec(dd, project_id, spec, serr)) return false;
            detail_out["ok"] = true;
            detail_out["arch"] = res.arch;
            detail_out["size"] = res.size;
            detail_out["sha256"] = res.sha256;
            detail_out["path"] = res.path;
            detail_out["elapsed_ms"] = res.elapsed_ms;
            detail_out["fixes"] = fixes;
            if (!res.output.empty()) detail_out["output"] = res.output;
            appendEvent(dd, project_id, act.username, "backend", "project.compile",
                        "编译插件动态库", fixes > 0 ? 4 : 3,
                        json{{"job_id", id}, {"ok", true}, {"arch", res.arch},
                             {"size", res.size}, {"sha256", res.sha256}, {"fixes", fixes},
                             {"elapsed_ms", res.elapsed_ms}}, fixes > 0 ? &spec : nullptr);
            return true;
        }

        if (name == "evaluation") {
            if (!blind) {
                serr = "只有盲测流水线可以执行等效评测";
                return false;
            }
            json eval_job = job;
            eval_job["status"] = "running";
            eval_job["stage"] = "evaluation";
            eval_job["stages"] = state.at("stages_result");
            pluginideeval::Result evaluation;
            pluginideeval::run(dd, eval_job, evaluation);
            detail_out = std::move(evaluation.report);
            detail_out["producer"] = "relay-evaluation-runner";
            detail_out["evaluation_job_id"] = id;
            detail_out["passed"] = evaluation.passed;
            detail_out["classification"] = evaluation.passed ? "passed" :
                evaluation.environment_error ? "environment_error" : "implementation_error";
            if (!detail_out.contains("environment_errors"))
                detail_out["environment_errors"] = evaluation.environment_error ? 1 : 0;
            const json& target = job.at("target");
            detail_out["device_id"] = jstr(target, "devid");
            detail_out["agent"] = jstr(target, "agent");
            detail_out["model"] = jstr(target, "model");
            detail_out["working_mode"] = jstr(target, "mode");
            detail_out["permission_mode"] = jstr(target, "permission_mode");
            detail_out["error"] = evaluation.error;
            const auto& snapshots = state.at("prompt_snapshots");
            std::string record_error;
            json evaluation_ids = json::object();
            for (auto it = snapshots.begin(); it != snapshots.end(); ++it) {
                bool used = false;
                for (const auto& stage : state.at("stages_result")) {
                    if (jstr(stage, "status") != "succeeded") continue;
                    const std::string stage_name = jstr(stage, "name");
                    const auto& stage_detail = stage.at("detail");
                    if (it.key() == "compile_fix") used |= stage_name == "compile" && jint(stage_detail, "fixes") > 0;
                    else if (it.key() == "verify") used |= stage_name == "verify" && jbool(stage_detail, "ai_reviewed");
                    else used |= stage_name == it.key();
                }
                if (!used) continue;
                json report = detail_out;
                const long long prompt_id = jint(it.value(), "id");
                report["prompt_id"] = prompt_id;
                report["prompt_version"] = jint(it.value(), "version");
                report["prompt_stage"] = it.key();
                const std::string benchmark = jstr(target.at("evaluation"), "benchmark");
                report["benchmark"] = benchmark;
                report["prompt_sha256"] = jstr(it.value(), "sha256");
                long long eval_id = 0;
                if (!dd.db->pluginIdePromptEvaluationRecordInternal(prompt_id, benchmark, dumpJ(report),
                                                                    act.username, eval_id, record_error)) {
                    serr = record_error;
                    return false;
                }
                evaluation_ids[it.key()] = eval_id;
            }
            detail_out["prompt_evaluations"] = std::move(evaluation_ids);
            if (!evaluation.passed) serr = evaluation.error.empty() ? "等效评测失败" : evaluation.error;
            appendEvent(dd, project_id, act.username, "backend", "prompt.evaluation",
                        evaluation.passed ? "提示词等效评测通过" : "提示词等效评测未通过", 4, detail_out);
            return evaluation.passed;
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
            if (!loadSoBytes(dd, project_id, norm, arch, so, serr)) return false;
            const std::string so_sha = rtutil::sha256Hex(so);
            if (blind || from_feedback) {
                std::string compiled_sha;
                for (const auto& rec : state.at("stages_result"))
                    if (jstr(rec, "name") == "compile" && jstr(rec, "status") == "succeeded")
                        compiled_sha = jstr(rec.at("detail"), "sha256");
                if (compiled_sha != so_sha) {
                    serr = "编译产物与当前作业不一致";
                    return false;
                }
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
            std::string dir = buildDir(dd, project_id, version, arch) + "/jobs/" +
                              std::to_string(jint(job, "id"));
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
            detail_out["so_sha256"] = so_sha;
            if (from_feedback) detail_out["review_id"] = jint(feedback, "review_id");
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
            if (!loadSoBytes(dd, project_id, norm, arch, so, serr)) return false;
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
            bool cok = pluginpublish::commitCore(dd, actor_copy, creq, cresp, cstatus, cerr, project_id);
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

    json detail;
    try {
        const bool ok = runStage(name, detail, err);
        return json{{"error", ok ? std::string() : (err.empty() ? "阶段执行失败" : err)},
                    {"detail", detail.is_object() ? detail : json::object()}};
    } catch (const PendingDeviceCall&) {
        return json{{"state", std::move(state)}};
    }
}

} // namespace

namespace {

AdminActor loadActor(const json& state) {
    const auto a = state.value("actor", json::object());
    AdminActor out;
    out.id = jint(a, "id");
    out.username = jstr(a, "username");
    out.role = jstr(a, "role");
    out.token_id = jint(a, "token_id");
    out.super = jbool(a, "super");
    out.all_devices = jbool(a, "all_devices");
    out.global_scope = jbool(a, "global_scope");
    out.is_client = jbool(a, "is_client");
    out.client_id = jint(a, "client_id");
    out.tenant_id = jint(a, "tenant_id");
    out.devices = a.value("devices", std::set<std::string>());
    out.perms = a.value("perms", std::set<std::string>());
    return out;
}

bool refreshActor(const AdminDeps& d, const AdminActor& actor, AdminActor& current) {
    current = actor;
    if (actor.id <= 0 || actor.is_client) return false;
    DbUser user;
    DbPermScope scope;
    if (!d.db->findUserById(actor.id, user) || user.status != "active") return false;
    if (actor.token_id > 0) {
        DbTokenSpec spec;
        long long uid = 0;
        std::string username, status, err;
        if (!d.db->adminTokenSpec(actor.token_id, spec, uid, username, &status, err) ||
            uid != actor.id || status != "active" || (spec.expires_at_ms && spec.expires_at_ms <= nowMs()) ||
            !d.db->permScopeOfAdminToken(actor.token_id, actor.id, scope)) return false;
    } else if (!d.db->permScopeOfUser(actor.id, scope)) {
        return false;
    }
    current.super = actor.super && scope.super;
    current.all_devices = (actor.super || actor.all_devices) && (scope.super || scope.all_devices);
    current.global_scope = (actor.super || actor.global_scope) && (scope.super || scope.all_devices || scope.global_scope);
    if (!scope.super && !scope.all_devices) {
        if (actor.super || actor.all_devices) current.devices = scope.devices;
        else for (auto it = current.devices.begin(); it != current.devices.end();) {
            if (!scope.devices.count(*it)) it = current.devices.erase(it);
            else ++it;
        }
    }
    if (!scope.super) {
        if (actor.super) current.perms = scope.resources;
        else for (auto it = current.perms.begin(); it != current.perms.end();) {
            if (!scope.resources.count(*it)) it = current.perms.erase(it);
            else ++it;
        }
    }
    return true;
}

bool mayStartDeviceCall(const AdminDeps& d, const AdminActor& actor, const std::string& devid) {
    AdminActor current;
    return !devid.empty() && refreshActor(d, actor, current) &&
           (current.super || current.all_devices || current.devices.count(devid)) &&
           actorPermAllowed(current, "device.plugin.read") &&
           actorPermAllowed(current, pluginWritePerm(devid, "coding-agent", "job_start"));
}

bool postDeviceRequest(const AdminDeps& d, Pending& pending, long long id, const std::string& devid,
                       const std::string& op, const json& params, uint32_t rid) {
    auto* relay = d.relay;
    if (!relay) return false;
    auto reply = std::make_shared<std::promise<json>>();
    const std::string payload = dumpJ(json{{"op", "plugin_call_write"},
                                          {"params", json{{"id", "coding-agent"}, {"op", op}, {"params", params}}}});
    if (!relay->postToLoop([relay, reply, devid, payload, rid]() {
            try {
                if (rid != 0) {
                    reply->set_value(json{{"body", relay->takeSysopResult(rid)}});
                } else {
                    uint32_t sent = 0;
                    std::string err;
                    bool permanent = false;
                    if (relay->startSysopQuery(devid.c_str(), payload, sent, err, &permanent))
                        reply->set_value(json{{"rid", sent}});
                    else
                        reply->set_value(json{{"transport_error", err}, {"permanent", permanent}});
                }
            } catch (...) {
                reply->set_value(json{{"transport_error", "设备通道异常"}});
            }
        })) return false;
    pending.emplace(id, reply->get_future().share());
    return true;
}

bool takeReady(Pending& pending, long long id, json& response) {
    auto it = pending.find(id);
    if (it == pending.end() || it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    response = it->second.get();
    pending.erase(it);
    return true;
}

json publicProgress(const json& snap) {
    return json{{"device_job_id", jstr(snap, "job_id")}, {"phase", jstr(snap, "phase")},
                {"elapsed_ms", jint(snap, "elapsed_ms")}, {"timeout_ms", jint(snap, "timeout_ms")},
                {"output_bytes", jint(snap, "output_bytes")}, {"device_heartbeat_ms", nowMs()}};
}

json completion(const json& snap, const json& previous) {
    const std::string state = jstr(snap, "state");
    if (state != "succeeded")
        return json{{"error", jstr(snap, "error", "设备编程任务失败")}, {"terminal", state}};
    const std::string text = jstr(snap, "reply", jstr(snap, "text", jstr(snap, "content")));
    const bool truncated = jbool(snap, "truncated");
    if (trimStr(text).empty() && !truncated) return json{{"error", "设备编程任务未返回内容"}};
    const std::string model = jstr(snap, "model");
    const std::string requested = jstr(previous, "session_id");
    std::string session = jstr(snap, "session_id");
    if (session.size() > 96 || session.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos) session.clear();
    if (!requested.empty() && session != requested)
        return json{{"error", "设备未确认续接项目原会话"}};
    const char* session_status = jbool(previous, "ide_session_fallback") ? "fallback" :
                                 !requested.empty() ? "resumed" : !session.empty() ? "new" : "unavailable";
    return json{{"session_id", session}, {"session_status", session_status}, {"doc", json{{"model", model.empty() ? jstr(previous, "model") : model},
                              {"choices", json::array({json{{"finish_reason", truncated ? "length" : "stop"},
                                 {"message", json{{"content", text}}}}})}}}};
}

void tickJob(const AdminDeps& d, long long now, long long id, Pending& requests, Pending& workers) {
    static const std::string epoch = AdminDb::randomHex(16);
    std::string job_raw, state_raw;
    bool found = false;
    if (!d.db->pluginIdeJobGet(id, job_raw, found) || !found) return;
    const json job = json::parse(job_raw, nullptr, false);
    if (!d.db->pluginIdeJobRuntimeGet(id, state_raw, found)) return;
    json state = json::parse(state_raw, nullptr, false);
    if (!found || !state.is_object()) {
        std::string err;
        d.db->pluginIdeJobProgress(id, "failed", jstr(job, "stage"), dumpJ(job.at("result")),
                                    "Relay 更新中断了旧版流水线，请重新提交", now, "{}", now, "", err);
        return;
    }
    state["epoch"] = epoch;
    const AdminActor actor = loadActor(state);
    const auto stages = state.at("stages").get<std::vector<std::string>>();
    const size_t index = (size_t)jint(state, "stage_index");
    if (index >= stages.size()) return;
    const std::string& name = stages[index];
    const std::string devid = jstr(job, "device_id");
    RunCtx c{d, id, jint(job, "project_id"), state.at("stages_result")};
    StageRec rec{index};
    const bool cancel = jbool(job, "cancel_requested");
    auto finish = [&](const std::string& status, const std::string& error, const json& detail = json::object()) {
        endStage(c, rec, status, detail, error);
        if (writeJob(c, status, name, state, error, true))
            appendEvent(d, c.project_id, actor.username, "backend", "pipeline.done",
                         status == "cancelled" ? "取消流水线" : "流水线未完成", 4,
                         json{{"job_id", id}, {"status", status}, {"stage", name}, {"error", error}});
    };
    auto persist = [&](json progress = json::object()) {
        state["stages_result"] = c.stages_result;
        return writeJob(c, "running", name, state, "", false, std::move(progress));
    };

    if (state.contains("remote")) {
        auto& remote = state.at("remote");
        const std::string device_job = jstr(remote, "device_job_id");
        auto finishRemote = [&](json result) {
            state["calls"].push_back(std::move(result));
            state.erase("remote");
            persist();
        };
        if (cancel && !jbool(remote, "submitted")) {
            finish("cancelled", "用户请求取消");
            return;
        }
        if (cancel && !remote.contains("cancel_until")) {
            remote["cancel_until"] = now + 60000;
            if (!persist(json{{"phase", "cancelling"}})) return;
        }
        if (cancel && now >= jint(remote, "cancel_until")) {
            requests.erase(id);
            finish("failed", "未能确认设备已取消；设备仍可能在运行");
            return;
        }
        if (!cancel && now >= jint(remote, device_job.empty() ? "submit_until" : "get_until")) {
            requests.erase(id);
            std::string error = device_job.empty() ? "设备未能确认接收开发任务" : "未能取回设备任务结果";
            const std::string transport = jstr(remote, "transport_error");
            if (!transport.empty()) error += "：" + transport;
            finish("timeout", error);
            return;
        }
        if (requests.count(id)) {
            json response;
            if (!takeReady(requests, id, response)) return;
            // 保留发送完成的请求编号，稍后只取非阻塞回执。
            if (jint(response, "rid") > 0) {
                remote.erase("transport_error");
                remote["rid"] = response.at("rid");
                remote["rid_until"] = now + 15000;
                persist(state.value("device_progress", json::object()));
                return;
            }
            const std::string transport = jstr(response, "transport_error");
            if (!transport.empty()) {
                if (!cancel && jbool(response, "permanent")) {
                    finishRemote(json{{"error", "无法发送设备请求：" + transport}});
                    return;
                }
                remote["transport_error"] = transport;
            }
            const std::string body = jstr(response, "body");
            if (body.empty() && jint(remote, "rid") && now < jint(remote, "rid_until")) return;
            const std::string op = jstr(remote, "op");
            remote.erase("rid");
            if (body.empty()) {
                remote["next_ms"] = now + 1000;
                persist(state.value("device_progress", json::object()));
                return;
            }
            const json reply = json::parse(body, nullptr, false);
            if (!jbool(reply, "ok")) {
                const std::string error = jstr(reply, "error", "设备返回异常");
                const bool missing = error.find("任务不存在") != std::string::npos;
                if (cancel) {
                    if (op == "job_cancel" && missing) finish("cancelled", "设备上没有待取消的任务");
                    else if (op == "job_get" && missing) finish("cancelled", "设备任务已结束或丢失");
                    else { remote["next_ms"] = now + 1000; persist(); }
                } else if (op == "job_start" && remote.at("params").contains("session_id") &&
                           (error.find("会话不存在或已删除") != std::string::npos ||
                            error.find("会话文件不存在") != std::string::npos ||
                            error.find("历史会话记录的工作目录不存在") != std::string::npos)) {
                    // 设备在创建作业前已确认会话不可用；工作目录错误之外的配置/传输故障不换会话。
                    remote["params"].erase("session_id");
                    remote["params"]["ide_session_fallback"] = true;
                    remote["request_id"] = jstr(remote, "request_id") + "-new";
                    remote["submit_until"] = now + 120000;
                    remote["next_ms"] = now;
                    remote["submitted"] = false;
                    persist(json{{"phase", "session_fallback"}});
                } else if (op == "job_start" && error.find("任务已达上限") != std::string::npos) {
                    remote["next_ms"] = now + 3000;
                    persist(json{{"phase", "waiting_capacity"}});
                } else {
                    finishRemote(json{{"error", missing ? "设备任务已丢失（Agent 或插件可能已重启）" : error}});
                }
                return;
            }
            const json snap = reply.value("data", json::object());
            const std::string device_state = jstr(snap, "state");
            if (op == "job_start") {
                const std::string cg = jstr(snap, "job_id");
                if (cg.empty()) { finishRemote(json{{"error", "设备未返回任务编号"}}); return; }
                remote["device_job_id"] = cg;
                remote["get_until"] = now + jint(remote.at("params"), "timeout_ms", 1800000) + 60000;
            } else if (op == "job_cancel") {
                if (device_state != "running") {
                    finish("cancelled", device_state == "cancelled" ? "设备任务已取消" : "设备任务已先结束，后续阶段未执行");
                    return;
                }
                remote["cancel_sent"] = true;
                remote["device_job_id"] = jstr(snap, "job_id", device_job);
            } else if (device_state != "running") {
                if (cancel) finish("cancelled", device_state == "cancelled" ? "设备任务已取消" : "设备任务已先结束，后续阶段未执行");
                else if (device_state == "timeout") finish("timeout", "设备编程任务达到执行时限");
                else finishRemote(completion(snap, remote.at("params")));
                return;
            }
            state["device_progress"] = publicProgress(snap);
            remote["next_ms"] = now;
            persist(state.at("device_progress"));
            return;
        }

        uint32_t rid = (uint32_t)jint(remote, "rid");
        if (rid != 0 && (jstr(remote, "epoch") != jstr(state, "epoch") ||
                         now >= jint(remote, "rid_until"))) {
            remote.erase("rid");
            rid = 0;
        }
        if (rid) {
            postDeviceRequest(d, requests, id, devid, jstr(remote, "op"), json::object(), rid);
            return;
        }
        if (now < jint(remote, "next_ms")) return;
        const std::string op = cancel && !jbool(remote, "cancel_sent") ? "job_cancel"
                               : device_job.empty() ? "job_start" : "job_get";
        json params;
        if (op == "job_start") {
            if (!mayStartDeviceCall(d, actor, devid)) {
                finishRemote(json{{"error", "没有该设备的编程权限，或提交身份已失效"}});
                return;
            }
            params = remote.at("params");
            params["request_id"] = remote.at("request_id");
            remote["submitted"] = true;
        } else if (!device_job.empty()) {
            params = json{{"id", device_job}};
        } else {
            params = json{{"request_id", remote.at("request_id")}};
        }
        remote["op"] = op;
        remote["epoch"] = state.at("epoch");
        json progress = state.value("device_progress", json::object());
        if (cancel) progress["phase"] = "cancelling";
        if (persist(progress)) postDeviceRequest(d, requests, id, devid, op, params, 0);
        return;
    }

    if (workers.count(id)) {
        json response;
        if (!takeReady(workers, id, response)) return;
        // 若上一轮已经提交发布/部署，本轮即使收到取消也不宣称撤销了外部副作用。
        if (cancel && name != "publish" && name != "deploy") {
            finish("cancelled", "用户请求取消");
            return;
        }
        if (response.contains("state")) {
            json next = std::move(response.at("state"));
            state = std::move(next);
            state.erase("local_epoch");
            persist();
            return;
        }
        const std::string error = jstr(response, "error");
        const json detail = response.value("detail", json::object());
        if (!error.empty()) { finish("failed", name + ": " + error, detail); return; }
        endStage(c, rec, "succeeded", detail, "");
        if (cancel && index + 1 < stages.size()) {
            if (writeJob(c, "cancelled", name, state, "当前阶段已生效，后续阶段未执行", true))
                appendEvent(d, c.project_id, actor.username, "backend", "pipeline.done", "取消后续流水线阶段", 4,
                            json{{"job_id", id}, {"status", "cancelled"}, {"stage", name}});
        } else if (index + 1 == stages.size()) {
            if (writeJob(c, "succeeded", "", state, "", true))
                appendEvent(d, c.project_id, actor.username, "backend", "pipeline.done", "流水线完成", 4,
                            json{{"job_id", id}, {"status", "succeeded"}, {"stages", stages.size()}});
        } else {
            state["stage_index"] = index + 1;
            state["calls"] = state["compiles"] = json::array();
            state.erase("device_progress");
            state.erase("local_epoch");
            persist();
        }
        return;
    }
    if (state.contains("local_epoch") && (name == "publish" || name == "deploy")) {
        finish("failed", "Relay 中断了可能已经生效的操作，请检查仓库或部署任务后再提交");
        return;
    }
    if (cancel) { finish("cancelled", "用户请求取消"); return; }
    if (workers.size() >= 2 || !d.spawn) return;
    AdminActor current;
    if (!refreshActor(d, actor, current) ||
        (!actorPermAllowed(current, "plugin.publish") && !actorPermAllowed(current, "plugin.write"))) {
        finish("failed", "提交身份已失效或已失去插件开发权限");
        return;
    }
    json row;
    std::string error;
    if (!loadProjectRow(d, c.project_id, row, error)) { finish("failed", error); return; }
    if (c.stages_result.size() == index) beginStage(c, name);
    state["local_epoch"] = state.at("epoch");
    if (!persist()) return;
    auto reply = std::make_shared<std::promise<json>>();
    if (d.spawn([d, current, job, state, row, name, reply]() {
            try {
                reply->set_value(executeStage(d, current, job, state, row, name));
            } catch (const std::exception& e) {
                logf_w_("[ide] stage %s: %s", name.c_str(), e.what());
                reply->set_value(json{{"error", "阶段执行异常"}});
            }
        })) {
        workers.emplace(id, reply->get_future().share());
    } else {
        state.erase("local_epoch");
        persist();
    }
}

} // namespace

void tick(const AdminDeps& d, long long now, Pending& requests, Pending& workers) {
    std::vector<long long> ids;
    if (!d.db->pluginIdeActiveIds(ids)) return;
    for (long long id : ids) {
        if (d.stop && d.stop->stopped()) break;
        try {
            tickJob(d, now, id, requests, workers);
        } catch (const std::exception& e) {
            logf_w_("[ide] job %lld: %s", id, e.what());
        }
    }
}

} // namespace pluginidepipeline
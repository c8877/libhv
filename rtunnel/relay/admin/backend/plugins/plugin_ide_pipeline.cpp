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
#include "plugin/plugin_host.hpp"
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
#include <thread>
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

// 普通开发完成后自动发布并安装部署验证；续开发、反馈迭代仍只产出候选包。
bool autoPublishRequested(const json& req) {
    if (jbool(req, "revise", false) || jbool(req, "no_publish", false)) return false;
    if (req.is_object() && req.contains("publish") && req["publish"].is_boolean() &&
        !req["publish"].get<bool>())
        return false;
    return true;
}

bool autoDeployRequested(const json& req) {
    if (!autoPublishRequested(req) || jbool(req, "no_deploy", false)) return false;
    if (req.is_object() && req.contains("deploy") && req["deploy"].is_boolean() &&
        !req["deploy"].get<bool>())
        return false;
    return true;
}

std::string bumpPatch(const std::string& version) {
    std::string core = version;
    size_t cut = core.find_first_of("-+");
    if (cut != std::string::npos) core = core.substr(0, cut);
    std::vector<std::string> parts;
    size_t s = 0;
    while (s <= core.size()) {
        size_t d = core.find('.', s);
        parts.push_back(core.substr(s, d == std::string::npos ? std::string::npos : d - s));
        if (d == std::string::npos) break;
        s = d + 1;
    }
    if (parts.size() != 3) return "0.1.0";
    for (const auto& part : parts) {
        if (part.empty() || part.find_first_not_of("0123456789") != std::string::npos)
            return "0.1.0";
    }
    unsigned long long major = strtoull(parts[0].c_str(), nullptr, 10);
    unsigned long long minor = strtoull(parts[1].c_str(), nullptr, 10);
    unsigned long long patch = strtoull(parts[2].c_str(), nullptr, 10);
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch + 1);
}

std::string bumpedVersionFor(const AdminDeps& d, const std::string& kind, const std::string& id,
                             const std::string& current) {
    std::string max_pub;
    if (d.db) d.db->pluginVersionMaxPublished(kind, id, max_pub);
    if (!max_pub.empty() && pluginplatform::compareSemver(current, max_pub) <= 0)
        return bumpPatch(max_pub);
    return current.empty() ? "0.1.0" : current;
}

// 当前账号只有一个开发者成员身份时自动作为 publisher；已保存 spec 的 publisher 若是
// 该账号所属开发者则沿用。无法自动判断时返回 false，由请求显式指定 publisher。
bool resolveAutoPublisher(const AdminDeps& d, const AdminActor& actor, const json& spec,
                          std::string& out, std::string& err) {
    out.clear();
    std::string mlist;
    if (!d.db || !d.db->pluginDevMembershipList(actor.id, mlist)) {
        err = "读取开发者成员关系失败";
        return false;
    }
    json mj = json::parse(mlist, nullptr, false);
    if (!mj.is_array() || mj.empty()) {
        err = "当前账号不属于任何开发者，自动发布前请先创建/加入开发者";
        return false;
    }
    const json& p = spec.contains("plugin") && spec["plugin"].is_object() ? spec["plugin"]
                                                                          : json::object();
    const std::string current = jstr(p, "publisher");
    if (!current.empty() && current != "official") {
        for (const auto& m : mj) {
            if (m.is_object() && jstr(m, "devkey") == current) {
                out = current;
                return true;
            }
        }
    }
    if (mj.size() == 1 && mj[0].is_object() && mj[0].contains("devkey") &&
        mj[0]["devkey"].is_string() && !mj[0]["devkey"].get<std::string>().empty()) {
        out = mj[0]["devkey"].get<std::string>();
        return true;
    }
    err = "当前账号属于多个开发者，自动发布需要显式指定 publisher";
    return false;
}

bool isPlaceholderSpec(const json& spec) {
    const json& p = spec.contains("plugin") && spec["plugin"].is_object() ? spec["plugin"]
                                                                          : json::object();
    const std::string id = jstr(p, "id");
    return id.rfind("ide-draft-", 0) == 0;
}

// 普通开发若插件已有发布版本，先递增 patch 并回写 spec，确保编译进 .so 的描述符
// 与发布清单版本一致，且不会撞上「版本已发布且不可覆盖」。
bool prepareAutoPublishVersionImpl(const AdminDeps& dd, const AdminActor& act, long long project_id,
                                   json& state, json& spec, const json& opts, std::string& err) {
    if (!autoPublishRequested(opts) || isPlaceholderSpec(spec)) return true;
    json norm, analysis;
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(dd, tax, err)) return false;
    if (!pluginide::normalizeSpec(spec, tax, norm, analysis, err)) {
        if (err.empty()) err = "当前 spec 校验失败";
        return false;
    }
    std::string kind = jstr(norm, "kind", "agent");
    std::string plugin_id = jstr(norm["plugin"], "id");
    std::string version = jstr(norm["plugin"], "version", "0.1.0");
    std::string bumped = bumpedVersionFor(dd, kind, plugin_id, version);
    bool changed = bumped != version;
    if (changed) norm["plugin"]["version"] = bumped;
    std::string pub_override = jstr(opts, "publisher");
    if (!pub_override.empty()) {
        if (jstr(norm["plugin"], "publisher") != pub_override) {
            norm["plugin"]["publisher"] = pub_override;
            changed = true;
        }
    } else {
        std::string current_pub = jstr(norm["plugin"], "publisher");
        std::string pub, perr;
        if (!resolveAutoPublisher(dd, act, norm, pub, perr)) {
            if (current_pub.empty() || current_pub == "official") {
                err = perr;
                return false;
            }
        } else if (!pub.empty() && current_pub != pub) {
            norm["plugin"]["publisher"] = pub;
            changed = true;
        }
    }
    if (!changed) return true;
    std::string next_chg = jstr(opts, "changelog");
    if (next_chg.empty()) next_chg = "自动开发版本 " + bumped;
    norm["plugin"]["changelog"] = next_chg;
    json analysis2;
    if (!pluginide::normalizeSpec(norm, tax, spec, analysis2, err)) {
        if (err.empty()) err = "自动递增版本后的 spec 校验失败";
        return false;
    }
    std::string save_err;
    if (!saveSpec(dd, project_id, spec, save_err)) {
        err = save_err;
        return false;
    }
    state["auto_version"] = bumped;
    return true;
}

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
        if (status == "needs_confirmation") res["planned_stages"] = state.at("stages");
        if (state.contains("prompt_snapshots") && state["prompt_snapshots"].is_object())
            res["prompt_snapshots"] = state["prompt_snapshots"];
        for (const auto& rec : c.stages_result) {
            const std::string name = jstr(rec, "name");
            if ((name == "compile" || name == "publish" || name == "deploy") &&
                jstr(rec, "status") == "succeeded")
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

bool prepareAutoPublishVersion(const AdminDeps& d, const AdminActor& actor, long long project_id,
                               json& state, json& spec, const json& opts, std::string& err) {
    return prepareAutoPublishVersionImpl(d, actor, project_id, state, spec, opts, err);
}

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
    if (jbool(req, "publish", false) || autoPublishRequested(req)) out_stages.push_back("publish");
    if (jbool(req, "deploy", false) || autoDeployRequested(req)) out_stages.push_back("deploy");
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

// 从 spec 中选一个只读、无必填参数的操作用于安装后的真实调用验证。
bool pickVerifyOp(const json& spec, std::string& op_name) {
    op_name.clear();
    if (!spec.is_object() || !spec.contains("ops") || !spec["ops"].is_array()) return false;
    for (const auto& op : spec["ops"]) {
        if (!op.is_object()) continue;
        if (jbool(op, "write", false)) continue;
        bool needs_params = false;
        if (op.contains("params") && op["params"].is_array()) {
            for (const auto& prm : op["params"]) {
                if (prm.is_object() && jbool(prm, "required", false)) {
                    needs_params = true;
                    break;
                }
            }
        }
        if (needs_params) continue;
        op_name = jstr(op, "name");
        if (!op_name.empty()) return true;
    }
    return false;
}

json callDevicePluginRaw(const AdminDeps& d, const std::string& devid, const std::string& op,
                         const json& params, int timeout_ms, std::string& err,
                         const std::function<void(const std::string&)>& note = nullptr) {
    err.clear();
    if (!d.relay) { err = "relay 数据面未就绪"; return json::object(); }
    auto* relay = d.relay;
    const std::string payload = dumpJ(json{{"op", op}, {"params", params}});
    auto start = std::make_shared<std::promise<json>>();
    if (!relay->postToLoop([relay, start, devid, payload]() {
            uint32_t rid = 0;
            std::string serr;
            bool permanent = false;
            if (relay->startSysopQuery(devid.c_str(), payload, rid, serr, &permanent))
                start->set_value(json{{"rid", rid}});
            else
                start->set_value(json{{"error", serr.empty() ? std::string("设备离线") : serr}});
        })) {
        err = "relay 事件循环不可用";
        return json::object();
    }
    json sres = start->get_future().get();
    if (jint(sres, "rid") <= 0) {
        err = jstr(sres, "error", "设备请求发送失败");
        return json::object();
    }
    uint32_t rid = (uint32_t)jint(sres, "rid");
    const long long deadline = nowMs() + std::max(2000, timeout_ms);
    if (note) note("等待设备返回");
    while (nowMs() < deadline) {
        auto take = std::make_shared<std::promise<std::string>>();
        if (!relay->postToLoop([relay, take, rid]() {
                take->set_value(relay->takeSysopResult(rid));
            })) {
            err = "relay 事件循环不可用";
            return json::object();
        }
        std::string body = take->get_future().get();
        if (!body.empty()) {
            json out = json::parse(body, nullptr, false);
            if (out.is_object()) return out;
            err = "设备返回了非法 JSON";
            return json::object();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    err = "设备插件调用超时";
    return json::object();
}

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
    json spec = row.value("spec", json::object());
    const std::string device_arch = jstr(opts, "device_arch");
    const std::string arch_req = jstr(opts, "arch", jstr(spec, "kind") == "agent" ? device_arch : std::string());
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
        const bool confirming = name == "generate" && jint(opts, "confirmation_job_id") > 0;
        in.clarification_context = opts.value("clarification_context", json());
        if (track_session && (name == "develop" || confirming || !calls.empty()) &&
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
            else if (track_session && confirming) state["remote"]["params"]["ide_session_fallback"] = true;
            throw PendingDeviceCall{};
        };
        return pluginideai::call(dd, in, out);
    };
    auto compile = [&](const json& norm, const std::string& src, const std::string& arch,
                       pluginidecompile::Result& res, std::string& error) {
        if (compile_index < compiles.size()) {
            const auto& previous = compiles.at(compile_index++);
            error = jstr(previous, "error");
            res.toolchain_error = jbool(previous, "toolchain_error");
            return false;
        }
        ++compile_index;
        if (pluginidecompile::compileAndSave(norm, src, arch, stateDirOf(dd), project_id, res, error))
            return true;
        compiles.push_back(json{{"error", error}, {"toolchain_error", res.toolchain_error}});
        return false;
    };
    auto maybeBumpBeforeCompile = [&]() -> bool {
        if (blind || from_feedback) return true;
        // 只有本次请求确实包含 publish 阶段时才改版本；显式 stages 只编译/打包不能
        // 因为默认策略而修改项目版本。
        if (!jbool(opts, "auto_publish", false) || !jbool(opts, "publish", false)) return true;
        std::string berr;
        if (!prepareAutoPublishVersion(dd, act, project_id, state, spec, opts, berr)) {
            err = berr;
            return false;
        }
        return true;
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
            in.allow_clarification = !blind;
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
            detail_out["session_status"] = track_session ? (session_status.empty() ? "unavailable" : session_status) : "unsupported";
            if (!out.clarification.empty()) {
                json meta{{"job_id", id}, {"stage", name}, {"session_status", detail_out["session_status"]},
                          {"prompt_id", out.prompt_id}};
                std::string message;
                if (!dd.db->pluginIdeMessageAppend(project_id, act.id, "assistant", "pipeline", "clarification",
                                                   out.clarification, meta, nullptr, message, serr)) return false;
                detail_out["clarification"] = out.clarification;
                detail_out["prompt_id"] = out.prompt_id;
                detail_out["prompt_version"] = out.prompt_version;
                if (state.contains("conversation_vision") && state["conversation_vision"].is_object())
                    detail_out["conversation_vision"] = state["conversation_vision"];
                return true;
            }
            appendConversation("assistant", "pipeline", "result", out.summary.empty() ? std::string("智能开发阶段完成") : out.summary,
                               json{{"job_id", id}, {"stage", name}, {"session_status", detail_out["session_status"]}, {"prompt_id", out.prompt_id}});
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
            if (!maybeBumpBeforeCompile()) { serr = err; return false; }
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
            while (!ok && !res.toolchain_error && fixes < max_fix) {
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
                detail_out["fixes"] = fixes;
                detail_out["toolchain_error"] = res.toolchain_error;
                serr = "编译失败" + (fixes > 0 ? "（已修复 " + std::to_string(fixes) + " 次）" : "") +
                       "：" + cerr;
                appendEvent(dd, project_id, act.username, "backend", "project.compile",
                            "编译失败", 3,
                            json{{"job_id", id}, {"ok", false}, {"fixes", fixes},
                                 {"error", cerr}});
                return false;
            }
            if ((fixes > 0 || state.contains("auto_version")) && !saveSpec(dd, project_id, spec, serr)) return false;
            detail_out["ok"] = true;
            if (state.contains("auto_version")) detail_out["auto_version"] = state.at("auto_version");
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
            mf["arch"] = arch;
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
            if (!pub_override.empty()) {
                mf["publisher"] = pub_override;
            } else if (autoPublishRequested(opts)) {
                std::string auto_pub, perr;
                if (resolveAutoPublisher(dd, act, norm, auto_pub, perr) && !auto_pub.empty())
                    mf["publisher"] = auto_pub;
            }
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
            // 只有已发布版本才允许安装；待审核状态如实返回，不冒充已发布。
            if (state == "pending" && jbool(opts, "deploy", false)) {
                serr = "插件已提交审核（pending），等待审核通过后可单独部署验证";
                appendEvent(dd, project_id, who, "backend", "project.publish", "插件进入待审核", 4,
                            json{{"job_id", id}, {"version", version}, {"arch", arch},
                                 {"state", state}, {"plugin_id", plugin_id},
                                 {"error", serr}});
                return false;
            }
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
            const std::string kind = jstr(spec, "kind", "agent");
            const std::string plugin_id = jstr(spec["plugin"], "id");
            const std::string version = jstr(opts, "deploy_version", jstr(spec["plugin"], "version", "0.1.0"));
            std::string arch;
            if (!pluginidecompile::resolveArch(arch_req, jstr(spec["plugin"], "arch", "all"), arch, serr))
                return false;
            detail_out = json{{"host", kind}, {"version", version}, {"arch", arch}, {"job_id", id}};
            std::string verify_op, verify_err;
            const bool can_verify = pickVerifyOp(spec, verify_op);
            pluginrepo::Pkg pkg;
            if (kind == "relay" || kind == "client") {
                if (!dd.cfg || dd.cfg->file_dir.empty()) {
                    serr = "relay 未配置文件仓库（file_dir）";
                    return false;
                }
                if (!pluginrepo::find(dd.cfg->file_dir, kind, plugin_id, version, arch, pkg, serr))
                    return false;
                std::string vstate;
                if (!dd.db->pluginVersionState(kind, plugin_id, pkg.version, pkg.arch, vstate) ||
                    (vstate != "published" && vstate != "deprecated")) {
                    serr = "插件版本未发布（当前状态: " + (vstate.empty() ? std::string("未知") : vstate) + "）";
                    return false;
                }
            }

            if (kind == "relay") {
                if (arch != pluginidecompile::hostArch()) {
                    serr = "当前 Relay 不能安装 " + arch + " 架构的插件";
                    return false;
                }
                auto finish = [&]() {
                    appendEvent(dd, project_id, act.username, "backend", "project.deploy",
                                serr.empty() ? "Relay 插件部署完成" : "Relay 插件部署验证失败", 4,
                                json{{"job_id", id}, {"result", detail_out}, {"error", serr}});
                    return serr.empty();
                };
                detail_out["verification"] = json{{"attempted", false}, {"ok", false}};
                detail_out["installed"] = false;
                if (pkg.pkg_rel.empty()) { serr = "仓库里缺少该版本的 tar.gz 安装包"; return finish(); }
                std::string abs, data;
                if (!adminRepoPath(dd.cfg->file_dir, pkg.pkg_rel, abs) || !readFileBytes(abs, data)) {
                    serr = "读取插件包失败";
                    return finish();
                }
                if (pkg.pkg_sha256.empty() || rtutil::sha256Hex(data) != pkg.pkg_sha256) {
                    serr = "插件包校验失败（缺少 SHA256 或 SHA256 不一致）";
                    return finish();
                }
                const std::string pkg_name = pkg.pkg_rel.substr(pkg.pkg_rel.find_last_of('/') + 1);
                std::string out_id, out_ver;
                const bool installed = rtplug::install(pkg_name, data, verify_err, &out_id, &out_ver);
                rtplug::PluginInfo info;
                if (out_id != plugin_id || out_ver != version || !rtplug::get(plugin_id, info) ||
                    info.active_version != version) {
                    serr = "安装未确认目标版本：" + (verify_err.empty() ? version : verify_err);
                    return finish();
                }
                detail_out["installed"] = true;
                detail_out["installed_version"] = info.active_version;
                if (!installed) detail_out["install_error"] = verify_err;
                verify_err.clear();
                const bool enabled = rtplug::enable(plugin_id, verify_err);
                const bool got_info = rtplug::get(plugin_id, info);
                detail_out["enabled"] = got_info && info.enabled;
                detail_out["loaded"] = got_info && info.loaded;
                if (!enabled || !got_info || !info.enabled || !info.loaded || info.active_version != version) {
                    serr = "插件已安装但未能启用目标版本：" + (verify_err.empty() ? version : verify_err);
                    return finish();
                }
                auto& verification = detail_out["verification"];
                if (!can_verify) {
                    verification["reason"] = "插件没有无必填参数的只读操作，未执行调用验证";
                    return finish();
                }
                rtplug::OpInfo oi;
                verification["op"] = verify_op;
                if (!rtplug::opInfo(plugin_id, verify_op, oi) || oi.write) {
                    serr = "已安装的插件未声明只读验证操作：" + verify_op;
                    verification["reason"] = serr;
                    return finish();
                }
                bool timed_out = false;
                const auto cr = rtplug::call(plugin_id, verify_op, "{}", std::max(2000, std::min(30000, oi.timeout_ms)), &timed_out);
                const json parsed = json::parse(cr.body, nullptr, false);
                const bool call_ok = !timed_out && jbool(parsed, "ok", false);
                verification["attempted"] = true;
                verification["ok"] = call_ok;
                if (!call_ok) {
                    verification["reason"] = timed_out ? "调用超时" : jstr(parsed, "error", "未返回成功结果");
                    serr = "插件已安装但调用验证失败：" + jstr(verification, "reason");
                }
                return finish();
            }

            // Client 插件没有 relay 侧远程安装队列，只如实记录需在客户端本机安装验证。
            if (kind == "client") {
                detail_out["host"] = "client";
                detail_out["skipped"] = true;
                detail_out["reason"] = "client 插件已发布到插件中心；client 插件没有 relay 侧远程安装队列，需在目标客户端控制台/CLI 本机安装验证";
                detail_out["verification"] = json{{"attempted", false}, {"ok", false},
                                                   {"reason", "需客户端本机安装验证"}};
                detail_out["version"] = version;
                detail_out["arch"] = arch;
                detail_out["job_id"] = id;
                appendEvent(dd, project_id, act.username, "backend", "project.deploy",
                            "Client 插件已发布，需在本机安装验证", 4,
                            json{{"job_id", id}, {"version", version}, {"arch", arch},
                                 {"host", "client"}, {"reason", detail_out["reason"]}});
                return true;
            }

            if (kind != "agent") {
                serr = "不支持的插件宿主类型: " + kind;
                return false;
            }
            json devids = json::array();
            if (opts.contains("deploy_devids") && opts["deploy_devids"].is_array())
                devids = opts["deploy_devids"];
            else if (!jstr(opts, "devid").empty())
                devids.push_back(jstr(opts, "devid"));
            if (devids.empty()) {
                serr = "未指定部署设备（deploy_devids 为空）";
                return false;
            }
            if (jbool(opts, "wait_deploy", true) &&
                (!actorPermAllowed(act, "device.plugin.write") || !actorPermAllowed(act, "device.plugin.read"))) {
                serr = "缺少 device.plugin.write 或 device.plugin.read 权限，不能在设备上启用和调用验证";
                return false;
            }
            if (dd.relay) {
                for (const auto& item : devids) {
                    if (!item.is_string() || (!act.super && !act.all_devices && !act.devices.count(item.get<std::string>()))) {
                        serr = "部署设备不在授权范围内";
                        return false;
                    }
                }
                const std::string mismatch = callRelayVia(dd, [dd, devids, arch]() {
                    for (const auto& item : devids) {
                        if (!item.is_string()) continue;
                        const std::string device = item.get<std::string>();
                        const std::string actual = dd.relay->agentArch(device.c_str());
                        if (!actual.empty() && actual != arch) return device + "（" + actual + "）";
                    }
                    return std::string();
                });
                if (!mismatch.empty()) {
                    serr = "目标设备架构与插件包 " + arch + " 不匹配，或无法确认设备架构：" + mismatch;
                    return false;
                }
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
            detail_out["host"] = "agent";
            detail_out["version"] = version;
            detail_out["arch"] = arch;
            detail_out["job_id"] = id;
            std::string batch = jstr(detail_out, "batch_id");
            const int created = detail_out.value("created", 0);
            const bool partial = !detail_out.value("skipped", json::array()).empty();
            if (batch.empty() || created <= 0) {
                serr = "未创建任何设备部署任务，请检查设备授权和安装包";
                return false;
            }
            if (partial) serr = "部分目标未创建部署任务，请查看跳过原因";
            if (jbool(opts, "wait_deploy", true)) {
                const long long deadline = nowMs() + 200000;
                json jobs = json::object();
                bool all_done = false;
                while (nowMs() < deadline) {
                    std::string raw;
                    if (dd.db->pluginJobs(batch, std::vector<std::string>(), raw)) {
                        json parsed = json::parse(raw, nullptr, false);
                        if (parsed.is_object()) {
                            jobs = parsed;
                            all_done = jobs.value("items", json::array()).size() == (size_t)created;
                            for (const auto& it : jobs.value("items", json::array())) {
                                std::string st = jstr(it, "status");
                                if (st == "queued" || st == "running") { all_done = false; break; }
                            }
                            if (all_done) break;
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                }
                detail_out["jobs"] = jobs.value("items", json::array());
                detail_out["summary"] = jobs.value("summary", json::object());
                detail_out["wait_timed_out"] = !all_done;
                json verify = json::array();
                bool any_failed = !all_done || partial;
                for (const auto& it : detail_out["jobs"]) {
                    std::string devid_it = jstr(it, "devid");
                    json vr;
                    vr["devid"] = devid_it;
                    std::string st = jstr(it, "status");
                    vr["install_status"] = st;
                    vr["install_error"] = jstr(it, "error");
                    if (st != "success") {
                        any_failed = true;
                        vr["verification"] = json{{"attempted", false}, {"ok", false},
                                                   {"reason", std::string("安装未成功")}};
                        verify.push_back(vr);
                        continue;
                    }
                    // 设备端模板默认禁用，先用 plugin_enable 打开，再调用只读操作验证。
                    json en = callDevicePluginRaw(dd, devid_it, "plugin_enable",
                                                  json{{"id", plugin_id}}, 10000, verify_err);
                    const auto active = en.value("data", json::object());
                    vr["active_version"] = jstr(active, "version");
                    bool en_ok = jbool(en, "ok", false) && jbool(active, "loaded", false) &&
                                 jstr(active, "version") == version;
                    vr["enabled"] = en_ok;
                    if (!en_ok && !verify_err.empty()) {
                        vr["enable_error"] = verify_err;
                    } else if (!en_ok) {
                        vr["enable_error"] = jstr(en, "error", "未确认目标版本已加载");
                    }
                    if (!en_ok) any_failed = true;
                    if (can_verify && en_ok) {
                        json call = callDevicePluginRaw(dd, devid_it, "plugin_call",
                                                        json{{"id", plugin_id}, {"op", verify_op},
                                                             {"params", json::object()}},
                                                        33000, verify_err);
                        bool call_ok = call.is_object() && jbool(call, "ok", false);
                        vr["verification"] = json{{"attempted", true}, {"ok", call_ok},
                                                   {"op", verify_op},
                                                   {"reason", call_ok ? std::string() :
                                                       (!verify_err.empty() ? verify_err
                                                                            : jstr(call, "error"))}};
                        if (!call_ok) any_failed = true;
                    } else {
                        vr["verification"] = json{{"attempted", false}, {"ok", false},
                                                   {"reason", en_ok ? "插件没有无必填参数的只读操作，未执行调用验证" : "未启用目标版本"}};
                    }
                    verify.push_back(vr);
                }
                detail_out["verify_items"] = verify;
                detail_out["verified"] = !any_failed && can_verify && !verify.empty();
                if (!any_failed && !can_verify) detail_out["reason"] = "设备已部署并启用，未执行调用验证";
                if (any_failed) serr = "部署或设备端调用验证未通过，请查看逐台结果";
            }
            appendEvent(dd, project_id, act.username, "backend", "project.deploy",
                        "部署插件到设备", 4,
                        json{{"job_id", id}, {"version", version}, {"arch", arch},
                             {"batch_id", batch},
                             {"created", detail_out.value("created", 0)}});
            return serr.empty();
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
                         status == "cancelled" ? "取消流水线" :
                         status == "needs_confirmation" ? "等待用户补充需求" : "流水线未完成", 4,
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
        if (!jstr(detail, "clarification").empty()) {
            if (cancel) finish("cancelled", "用户请求取消", detail);
            else finish("needs_confirmation", "", detail);
            return;
        }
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
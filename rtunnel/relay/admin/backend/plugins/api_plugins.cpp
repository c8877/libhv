// 插件平台 API：包仓库（列表/详情/文档/下载/入库/删除）、开放平台发布审核与批量部署。
//
// 仓库按 plugins/<kind>/<id>/<version>/<arch>/ 存放（kind=agent/relay/client），设备侧安装由调度器逐设备推送
// （见 plugin_scheduler.cpp）。元数据 v2、开发者归属、版本状态（pending/published/...）与评分统计
// 存 SQLite（admin_db_plugin_platform.cpp）。这里只做校验、状态流转、落库和审计。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/hash_util.hpp"
#include "device/proxy_util.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_publish.hpp"
#include "plugins/plugin_rank.hpp"
#include "plugins/plugin_repo.hpp"
#include "plugins/plugin_service.hpp"
#include "plugins/plugin_signer.hpp"

#include "common/logging.hpp"
#include "common/fs_util.hpp"
#include "cpputil/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>

#include <sys/stat.h>
#include <sys/types.h>

using nlohmann::json;

namespace {

std::string jstrOf(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}

long long jintOf(const json& j, const char* k, long long def = 0) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    if (it == j.end()) return def;
    if (it->is_number_integer()) return it->get<long long>();
    if (it->is_number()) return (long long)it->get<double>();
    return def;
}

bool jboolOf(const json& j, const char* k, bool def = false) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    if (it == j.end()) return def;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0;
    return def;
}

std::string lowerStr(const std::string& s) {
    std::string o = s;
    for (auto& c : o) c = (char)std::tolower((unsigned char)c);
    return o;
}

json versionJson(const pluginrepo::Pkg& p) {
    json v;
    v["version"] = p.version;
    v["arch"] = p.arch;
    v["size"] = p.size;
    v["sha256"] = p.sha256;
    v["mtime_ms"] = p.mtime_ms;
    v["kind"] = p.kind;
    v["doc"] = !p.doc_rel.empty();
    v["download"] = "/api/v1/plugins/" + p.kind + "/" + p.id + "/download?version=" + p.version +
                    "&arch=" + p.arch;
    if (!p.changelog.empty()) v["changelog"] = p.changelog;
    return v;
}

bool readFileAll(const std::string& path, std::string& out, std::string& err,
                 size_t max = 8 * 1024 * 1024) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) {
        err = "文件不存在";
        return false;
    }
    char buf[65536];
    size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        out.append(buf, n);
        if (out.size() > max) {
            fclose(fp);
            err = "文件过大";
            return false;
        }
    }
    bool bad = ferror(fp) != 0;
    fclose(fp);
    if (bad) {
        err = "读取文件失败";
        return false;
    }
    return true;
}

bool writeFileBytes(const std::string& path, const std::string& data) {
    FILE* fp = fopen(path.c_str(), "wb");
    if (!fp) return false;
    size_t n = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), fp);
    bool ok = fclose(fp) == 0 && n == data.size();
    return ok;
}


// 插件包上传：先落到 plugins/_incoming/<id>/，再由 /plugins/commit 收进版本目录。
// 复用文件仓库的分片协议（?append=1&upload=..&offset=..、?finalize=1），但只允许写
// 这个固定前缀，避免 plugin.write 变成任意文件写入。
bool actorOwnsDevidIn(const AdminDeps& d, const AdminActor& a, const std::string& devid) {
    if (devid.empty()) return false;
    if (a.is_client) {
        long long t = 0;
        if (d.db == nullptr || !d.db->deviceTenant(devid, t) || t != a.tenant_id) return false;
    }
    if (a.super || a.all_devices) return true;
    return a.devices.count(devid) > 0;
}

bool validPluginIncomingDir(const std::string& dir) {
    if (dir.size() > 64 || dir.find("..") != std::string::npos || !adminValidRepoPath(dir))
        return false;
    const std::string prefix = "plugins/_incoming/";
    if (dir.compare(0, prefix.size(), prefix) != 0) return false;
    std::string rest = dir.substr(prefix.size());
    size_t slash = rest.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= rest.size()) return false;
    std::string kind = rest.substr(0, slash);
    std::string sub = rest.substr(slash + 1);
    if (!pluginrepo::validKind(kind)) return false;
    if (sub.find('/') != std::string::npos) return false;
    return true;
}

void handlePluginUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    std::string dir = urlDecode(ctx->param("dir"));
    if (!validPluginIncomingDir(dir)) {
        apiBad(ctx, "上传目录不合法（应为 plugins/_incoming/<agent|relay|client>/<随机目录>）");
        return;
    }
    std::string abs;
    if (d.cfg->file_dir.empty() || !adminRepoPath(d.cfg->file_dir, dir, abs) ||
        !rtfs::mkdirs(abs, 0700)) {
        apiBad(ctx, "无法创建上传目录");
        return;
    }
    adminFileUpload(d, ctx, role, dir);
}

int handlePluginUploadStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string dir = urlDecode(ctx->param("dir"));
    if (!validPluginIncomingDir(dir)) {
        apiBad(ctx, "上传目录不合法（应为 plugins/_incoming/<agent|relay|client>/<随机目录>）");
        return (int)ctx->response->status_code;
    }
    return adminUploadStatus(d, ctx);
}

bool matchQuery(const pluginsvc::Catalog& c, const json& profile, const std::string& qraw) {
    std::string q = lowerStr(qraw);
    if (q.empty()) return true;
    std::string kind = jstrOf(profile, "kind");
    std::string id = jstrOf(profile, "plugin_id");
    std::string name = pluginsvc::profileText(c, kind, id, "name", id);
    std::string desc = pluginsvc::profileText(c, kind, id, "description", "");
    std::string hay = kind + "/" + id + " " + id + " " + name + " " + desc;
    if (profile.contains("tags") && profile["tags"].is_array())
        for (auto& t : profile["tags"])
            if (t.is_string()) hay += " " + t.get<std::string>();
    if (profile.contains("keywords") && profile["keywords"].is_array())
        for (auto& t : profile["keywords"])
            if (t.is_string()) hay += " " + t.get<std::string>();
    const json* dev = pluginsvc::findDev(c, jintOf(profile, "developer_id"));
    if (dev) hay += " " + jstrOf(*dev, "devkey") + " " + jstrOf(*dev, "name");
    hay = lowerStr(hay);
    if (hay.find(q) != std::string::npos) return true;
    // 标签别名：q 命中 alias 等价于命中主标签
    if (c.taxonomy.contains("aliases") && c.taxonomy["aliases"].is_array()) {
        for (auto& a : c.taxonomy["aliases"]) {
            if (!a.is_object()) continue;
            std::string alias = lowerStr(jstrOf(a, "alias"));
            std::string tag = lowerStr(jstrOf(a, "tag"));
            if (alias == q && hay.find(tag) != std::string::npos) return true;
        }
    }
    return false;
}

json detailSimilar(const pluginsvc::Catalog& catalog, const std::string& kind, const std::string& id,
                   int limit, const pluginplatform::RankWeights& w, long long now_ms) {
    json out = json::array();
    if (limit < 1) limit = 5;
    if (limit > 20) limit = 20;
    pluginplatform::PluginFeatures self = pluginsvc::featuresOf(catalog, kind, id);
    std::vector<pluginsvc::RankEntry> cands;
    for (auto& kv : catalog.profiles) {
        const json& p = kv.second;
        std::string k = jstrOf(p, "kind"), pid = jstrOf(p, "plugin_id");
        if (k == kind && pid == id) continue;
        if (!pluginsvc::profileVisiblePublic(p)) continue;
        pluginsvc::RankEntry e;
        e.kind = k;
        e.id = pid;
        e.f = pluginsvc::featuresOf(catalog, k, pid);
        cands.push_back(e);
    }
    std::vector<double> hot;
    pluginsvc::computeHotScores(cands, w, now_ms, hot);
    struct Sim {
        size_t i;
        double score;
    };
    std::vector<Sim> sims;
    for (size_t i = 0; i < cands.size(); ++i) {
        double sc = pluginplatform::similarity(self, cands[i].f, w, now_ms, hot[i]);
        if (sc <= 0) continue;
        sims.push_back({i, sc});
    }
    std::sort(sims.begin(), sims.end(), [&](const Sim& a, const Sim& b) {
        if (a.score != b.score) return a.score > b.score;
        if (cands[a.i].kind != cands[b.i].kind) return cands[a.i].kind < cands[b.i].kind;
        return cands[a.i].id < cands[b.i].id;
    });
    for (size_t n = 0; n < sims.size() && (int)n < limit; ++n) {
        auto& e = cands[sims[n].i];
        json item = pluginsvc::buildItem(catalog, e.kind, e.id, hot[sims[n].i], false, false);
        item["similarity"] = sims[n].score;
        item["reason"] = pluginplatform::similarityReason(self, e.f);
        out.push_back(item);
    }
    return out;
}

// 统计里 ratings 分布（详情/评论共用）
json ratingsSummary(const pluginsvc::Catalog& c, const std::string& kind, const std::string& id) {
    json sum;
    auto it = c.stats.find(pluginsvc::pluginKey(kind, id));
    if (it != c.stats.end()) {
        const json& s = it->second;
        json hist = s.contains("ratings") && s["ratings"].is_array() ? s["ratings"]
                                                                     : json::array({0, 0, 0, 0, 0});
        sum = json{{"rating_avg", s.value("rating_avg", 0.0)},
                   {"rating_count", jintOf(s, "rating_count")},
                   {"review_count", jintOf(s, "review_count")},
                   {"ratings", hist}};
    } else {
        sum = json{{"rating_avg", 0.0}, {"rating_count", 0}, {"review_count", 0},
                   {"ratings", json::array({0, 0, 0, 0, 0})}};
    }
    return sum;
}

} // namespace

void handlePluginRepoList(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    if (!kind.empty() && !pluginrepo::validKind(kind)) {
        apiBad(ctx, "kind 只能是 agent/relay/client");
        return;
    }
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    auto scope = pluginsvc::actorScope(d);
    std::string q = ctx->param("q");
    std::string ftype = ctx->param("type");
    std::string fcat = ctx->param("category");
    std::string ftag = ctx->param("tag");
    std::string fpublisher = ctx->param("publisher");
    std::string state_req = ctx->param("state");
    if (state_req.empty()) state_req = "published";
    std::string sort = ctx->param("sort");
    if (sort.empty()) sort = "hot";
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 20;
    if (page_size > 100) page_size = 100;
    const bool privileged = scope.reviewer || scope.super;
    long long now = AdminDb::nowMs();

    std::vector<pluginsvc::RankEntry> entries;
    std::vector<std::string> state_ok;
    for (auto& kv : catalog.profiles) {
        const json& p = kv.second;
        std::string k = jstrOf(p, "kind");
        std::string id = jstrOf(p, "plugin_id");
        if (!kind.empty() && k != kind) continue;
        long long dev_id = jintOf(p, "developer_id");
        bool own = scope.inDev(dev_id);
        std::string pstate = jstrOf(p, "state", "published");
        bool vis = false;
        if (state_req == "all")
            vis = privileged || own || pstate == "published" || pstate == "deprecated";
        else if (privileged || own)
            vis = pstate == state_req;
        else if (state_req == "deprecated")
            vis = pstate == "deprecated";
        else if (state_req == "published")
            vis = pstate == "published";
        if (!vis) continue;
        if (!ftype.empty() && jstrOf(p, "type") != ftype) continue;
        if (!fcat.empty() && jstrOf(p, "category") != fcat) continue;
        if (!ftag.empty()) {
            bool tag_ok = false;
            if (p.contains("tags") && p["tags"].is_array())
                for (auto& t : p["tags"])
                    if (t.is_string() && lowerStr(t.get<std::string>()) == lowerStr(ftag))
                        tag_ok = true;
            if (!tag_ok) continue;
        }
        if (!fpublisher.empty()) {
            const json* dev = pluginsvc::findDev(catalog, dev_id);
            if (!dev || jstrOf(*dev, "devkey") != fpublisher) continue;
        }
        if (!q.empty() && !matchQuery(catalog, p, q)) continue;
        pluginsvc::RankEntry e;
        e.kind = k;
        e.id = id;
        e.f = pluginsvc::featuresOf(catalog, k, id);
        e.w_downloads = e.f.download_count;
        e.w_installs = e.f.install_count;
        entries.push_back(e);
    }
    auto w = pluginsvc::loadRankWeights(d);
    std::vector<double> hot;
    pluginsvc::computeHotScores(entries, w, now, hot);
    std::map<std::string, double> hot_map;
    for (size_t i = 0; i < entries.size(); ++i)
        hot_map[pluginsvc::pluginKey(entries[i].kind, entries[i].id)] = hot[i];
    pluginsvc::sortRankEntries(entries, sort, w, now);
    int total = (int)entries.size();
    int start = (page - 1) * page_size;
    json items = json::array();
    for (int i = start; i < total && i < start + page_size; ++i) {
        auto& e = entries[i];
        const json* p = pluginsvc::findProfile(catalog, e.kind, e.id);
        bool own = p && scope.inDev(jintOf(*p, "developer_id"));
        double hs = hot_map.count(pluginsvc::pluginKey(e.kind, e.id))
                        ? hot_map[pluginsvc::pluginKey(e.kind, e.id)]
                        : 0.0;
        json item = pluginsvc::buildItem(catalog, e.kind, e.id, hs, true, privileged || own);
        items.push_back(item);
    }
    apiJson(ctx, json{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size}});
}

void handlePluginRepoGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(id)) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    const json* p = pluginsvc::findProfile(catalog, kind, id);
    if (!p) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    auto scope = pluginsvc::actorScope(d);
    if (!pluginsvc::profileVisibleTo(scope, *p)) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    long long now = AdminDb::nowMs();
    auto w = pluginsvc::loadRankWeights(d);
    std::vector<std::pair<std::string, std::string>> cands;
    for (auto& kv : catalog.profiles)
        if (pluginsvc::profileVisiblePublic(kv.second))
            cands.push_back({jstrOf(kv.second, "kind"), jstrOf(kv.second, "plugin_id")});
    double hot = pluginsvc::hotScoreOf(catalog, kind, id, w, cands, now);
    bool own = scope.inDev(jintOf(*p, "developer_id"));
    json out = pluginsvc::buildItem(catalog, kind, id, hot, true, scope.reviewer || scope.super || own);
    const json* dev = pluginsvc::findDev(catalog, jintOf(*p, "developer_id"));
    out["profile"] = json{{"type", jstrOf(*p, "type")},
                          {"category", jstrOf(*p, "category")},
                          {"tags", p->value("tags", json::array())},
                          {"keywords", p->value("keywords", json::array())},
                          {"license", jstrOf(*p, "license")},
                          {"homepage", jstrOf(*p, "homepage")},
                          {"repository", jstrOf(*p, "repository")},
                          {"publisher", dev ? jstrOf(*dev, "devkey") : std::string()},
                          {"state", jstrOf(*p, "state", "published")},
                          {"latest_version", jstrOf(*p, "latest_version")},
                          {"updated_ms", jintOf(*p, "updated_ms")}};
    if (dev) out["profile"]["developer"] = *dev;
    out["profile"]["devkey"] = dev ? jstrOf(*dev, "devkey") : std::string();
    out["reviews_summary"] = ratingsSummary(catalog, kind, id);
    json recs = json::array();
    auto rit = catalog.recommendations.find(pluginsvc::pluginKey(kind, id));
    if (rit != catalog.recommendations.end())
        for (auto& r : rit->second)
            recs.push_back(json{{"slot", jstrOf(r, "slot")}, {"sort", jintOf(r, "sort")},
                                {"remark", jstrOf(r, "remark")}});
    out["recommendations"] = recs;
    int limit = atoi(ctx->param("similar_limit").c_str());
    if (limit <= 0) limit = 5;
    out["similar"] = detailSimilar(catalog, kind, id, limit, w, now);
    if (pluginsvc::profileVisiblePublic(*p)) {
        std::string st = jstrOf(*p, "state", "published");
        if (st == "published" || st == "deprecated")
            d.db->pluginRecordMetric(kind, id, "view");
    }
    apiJson(ctx, out);
}

void handlePluginRepoDoc(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    std::string arch = ctx->param("arch");
    std::string err;
    std::string doc = pluginrepo::readDoc(d.cfg->file_dir, kind, id, version, arch, err);
    if (!err.empty() && doc.empty()) {
        apiNotFound(ctx, err);
        return;
    }
    ctx->send(doc, TEXT_MARKDOWN);
}

void handlePluginRepoDownload(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    std::string arch = ctx->param("arch");
    pluginrepo::Pkg p;
    std::string err;
    if (!pluginrepo::find(d.cfg->file_dir, kind, id, version, arch, p, err)) {
        apiNotFound(ctx, err);
        return;
    }
    // 状态校验：默认只给已发布/废弃版本；pending 仅审核员/所属开发者可预览
    pluginsvc::Catalog catalog;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    std::string state;
    d.db->pluginVersionState(kind, id, p.version, p.arch, state);
    if (state.empty()) state = "published";
    bool allowed = state == "published" || state == "deprecated";
    auto scope = pluginsvc::actorScope(d);
    const json* prof = pluginsvc::findProfile(catalog, kind, id);
    bool own = prof && scope.inDev(jintOf(*prof, "developer_id"));
    std::string inc = ctx->param("include_pending");
    if (!allowed && inc == "1" && (scope.reviewer || scope.super || own)) allowed = true;
    if (!allowed) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "插件版本未发布（当前状态: " + state + "）");
        return;
    }
    bool want_pkg = ctx->param("pkg") == "1";
    std::string rel = want_pkg ? p.pkg_rel : p.so_rel;
    if (want_pkg && rel.empty()) {
        apiNotFound(ctx, "仓库里缺少该版本的 tar.gz 安装包");
        return;
    }
    std::string abs;
    if (!adminRepoPath(d.cfg->file_dir, rel, abs)) {
        apiBad(ctx, "仓库路径不合法");
        return;
    }
    std::string body;
    if (!readFileAll(abs, body, err, 32 * 1024 * 1024)) {
        apiNotFound(ctx, err);
        return;
    }
    if (state == "published" || state == "deprecated")
        d.db->pluginRecordMetric(kind, id, "download");
    ctx->response->headers["Content-Disposition"] =
        "attachment; filename=\"" +
        (want_pkg ? id + "-" + p.version + "-" + p.arch + ".tar.gz" : "lib" + id + ".so") + "\"";
    if (want_pkg && !p.pkg_sha256.empty())
        ctx->response->headers["X-Package-Sha256"] = p.pkg_sha256;
    // send(str) 默认把 content_type 改回 JSON，二进制/文档必须显式传类型
    ctx->send(body, want_pkg ? APPLICATION_GZIP : APPLICATION_OCTET_STREAM);
}

void handlePluginRepoDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    std::string arch = ctx->param("arch");
    std::string err;
    if (!pluginrepo::remove(d.cfg->file_dir, kind, id, version, arch, err)) {
        apiBad(ctx, err);
        return;
    }
    std::string derr;
    d.db->pluginVersionDelete(kind, id, version, arch, derr);
    writeAudit(d, currentActorSnapshot().username, "plugin.write",
               "delete repo " + kind + "/" + id + " " + version + " " + arch);
    apiJson(ctx, json{{"ok", true}});
}

// 上传落到 plugins/_incoming/<dir>，这里按开放平台标准校验元数据/文档/版本/归属，
// 重新打包并签名后写仓库与 DB（默认 pending，具备审核权限或开发者 auto_publish 直发 published）。
namespace pluginpublish {

bool commitCore(const AdminDeps& d, const AdminActor& actor, const json& req, json& resp,
                int& status, std::string& err, long long ide_project_id,
                long long ide_feedback_job_id, const std::string& ide_verification) {
    resp = json::object();
    status = HTTP_STATUS_OK;
    err.clear();
    std::string kind = reqStr(req, "kind");
    if (kind.empty()) kind = "agent";
    if (!pluginrepo::validKind(kind)) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "kind 只能是 agent/relay/client"; return false; }
        return false;
    }
    std::string id = reqStr(req, "id");
    std::string version = reqStr(req, "version");
    std::string arch = reqStr(req, "arch");
    std::string dir = reqStr(req, "dir");
    std::string name = reqStr(req, "name");
    std::string label = reqStr(req, "label");
    std::string description = reqStr(req, "description");
    std::string changelog = reqStr(req, "changelog");
    std::string doc = reqStr(req, "doc");
    if (!pluginrepo::validId(id) || !pluginrepo::validVersion(version) ||
        !pluginrepo::validArch(arch)) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "id / 版本 / 架构不合法"; return false; }
        return false;
    }
    if (dir.empty() || !validPluginIncomingDir(dir) ||
        dir.compare(0, std::string("plugins/_incoming/" + kind + "/").size(),
                    "plugins/_incoming/" + kind + "/") != 0) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "上传目录不合法（应为 plugins/_incoming/" + kind + "/<随机目录>）"; return false; }
        return false;
    }
    if (name.empty()) name = "lib" + id + ".so";
    if (name != "lib" + id + ".so" || name.find('/') != std::string::npos) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "插件文件名必须为 lib" + id + ".so"; return false; }
        return false;
    }
    const bool can_write = actorPermAllowed(actor, "plugin.write");
    const bool can_publish = actorPermAllowed(actor, "plugin.publish");
    if (!can_write && !can_publish) {
        { status = HTTP_STATUS_FORBIDDEN; err = "forbidden"; return false; }
        return false;
    }

    // 组装元数据（优先请求里的完整 plugin.json，缺省再回退顶层字段）
    json mf = req.contains("meta") && req["meta"].is_object() ? req["meta"] : json::object();
    auto ensureStr = [&](const char* k, const std::string& v) {
        if ((!mf.contains(k) || !mf[k].is_string() || mf[k].get<std::string>().empty()) &&
            !v.empty())
            mf[k] = v;
    };
    ensureStr("id", id);
    ensureStr("kind", kind);
    ensureStr("name", label);
    ensureStr("version", version);
    ensureStr("arch", arch);
    ensureStr("description", description);
    if (!changelog.empty()) mf["changelog"] = changelog;
    if (req.contains("publisher") && req["publisher"].is_string())
        ensureStr("publisher", req["publisher"].get<std::string>());
    if (req.contains("developer") && req["developer"].is_string())
        ensureStr("publisher", req["developer"].get<std::string>());
    if (req.contains("type") && req["type"].is_string())
        ensureStr("type", req["type"].get<std::string>());
    if (req.contains("category") && req["category"].is_string())
        ensureStr("category", req["category"].get<std::string>());
    if (req.contains("license") && req["license"].is_string())
        ensureStr("license", req["license"].get<std::string>());
    if (req.contains("homepage") && req["homepage"].is_string())
        ensureStr("homepage", req["homepage"].get<std::string>());
    if (req.contains("repository") && req["repository"].is_string())
        ensureStr("repository", req["repository"].get<std::string>());
    if (req.contains("tags") && req["tags"].is_array() && !mf.contains("tags"))
        mf["tags"] = req["tags"];
    if (req.contains("keywords") && req["keywords"].is_array() && !mf.contains("keywords"))
        mf["keywords"] = req["keywords"];
    if (!mf.contains("publisher") || !mf["publisher"].is_string() ||
        mf["publisher"].get<std::string>().empty()) {
        // 未显式给 publisher：发布账号只属于一个开发者时自动推断
        std::string mlist;
        if (d.db->pluginDevMembershipList(actor.id, mlist)) {
            json mj = json::parse(mlist, nullptr, false);
            if (mj.is_array() && mj.size() == 1 && mj[0].is_object() && mj[0].contains("devkey") &&
                mj[0]["devkey"].is_string()) {
                mf["publisher"] = mj[0]["devkey"].get<std::string>();
            } else if (mj.is_array() && mj.size() > 1) {
                { status = HTTP_STATUS_BAD_REQUEST; err = "当前账号属于多个开发者，请用 --developer 指定 publisher（或 plugin.json 写明）"; return false; }
                return false;
            } else {
                { status = HTTP_STATUS_BAD_REQUEST; err = "缺少 publisher（开发者 devkey），且当前账号不属于任何开发者"; return false; }
                return false;
            }
        }
    }
    if (!mf.contains("schema")) {
        if (req.contains("schema") && req["schema"].is_number_integer())
            mf["schema"] = req["schema"];
        else
            mf["schema"] = 2;
    }
    if (mf.contains("id") && mf["id"].is_string() && mf["id"].get<std::string>() != id) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "plugin.json 的 id 与请求不一致"; return false; }
        return false;
    }
    if (mf.contains("kind") && mf["kind"].is_string() && mf["kind"].get<std::string>() != kind) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "plugin.json 的 kind 与请求不一致"; return false; }
        return false;
    }
    if (mf.contains("version") && mf["version"].is_string() &&
        mf["version"].get<std::string>() != version) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "plugin.json 的 version 与请求不一致"; return false; }
        return false;
    }
    if (mf.contains("arch") && mf["arch"].is_string()) {
        const std::string mf_arch = mf["arch"].get<std::string>();
        if (mf_arch != arch && mf_arch != "all") {
            { status = HTTP_STATUS_BAD_REQUEST; err = "plugin.json 的 arch 与请求不一致"; return false; }
            return false;
        }
    }
    changelog = mf.contains("changelog") && mf["changelog"].is_string()
                    ? mf["changelog"].get<std::string>()
                    : std::string();
    mf["changelog"] = changelog;

    // 类型/分类字典（只允许启用的条目）
    std::string tax_json;
    if (!d.db->pluginTaxonomyJson(tax_json)) {
        { status = HTTP_STATUS_INTERNAL_SERVER_ERROR; err = "读取插件字典失败"; return false; }
        return false;
    }
    json tj = json::parse(tax_json, nullptr, false);
    pluginplatform::Taxonomy tax;
    if (tj.is_object()) {
        for (auto& t : tj.value("types", json::array()))
            if (t.is_object() && jboolOf(t, "enabled", true)) tax.types.push_back(jstrOf(t, "key"));
        for (auto& c : tj.value("categories", json::array()))
            if (c.is_object() && jboolOf(c, "enabled", true))
                tax.cat_type[jstrOf(c, "key")] = jstrOf(c, "type_key");
    }
    if (!pluginplatform::prepareMeta(mf, tax, true, err)) {
        { status = HTTP_STATUS_BAD_REQUEST; /* err preserved */; return false; }
        return false;
    }
    // 文档：请求带 doc，否则尝试从上传目录读取 README.md
    if (doc.empty()) {
        std::string abs;
        if (adminRepoPath(d.cfg->file_dir, dir + "/README.md", abs)) {
            std::string rerr;
            readFileAll(abs, doc, rerr, 256 * 1024);
        }
    }
    bool has_ops = (mf.contains("ops") && mf["ops"].is_array() && !mf["ops"].empty()) ||
                   (mf.contains("ops_json") && mf["ops_json"].is_string() &&
                    !mf["ops_json"].get<std::string>().empty());
    if (!pluginplatform::validateReadme(doc, has_ops, err)) {
        { status = HTTP_STATUS_BAD_REQUEST; /* err preserved */; return false; }
        return false;
    }

    // 开发者归属/权限
    std::string publisher = mf.value("publisher", std::string());
    long long dev_id = 0;
    if (!d.db->pluginDevGetByDevkey(publisher, dev_id, err)) {
        { status = HTTP_STATUS_BAD_REQUEST; if (err.empty()) err = "开发者不存在"; return false; }
        return false;
    }
    std::string dk, dname, dbio, dcontact, dhome, dstatus;
    long long downer = 0;
    int dverified = 0, dauto = 0;
    if (!d.db->pluginDevInfo(dev_id, dk, downer, dverified, dauto, dstatus, dname, dbio, dcontact,
                             dhome, err)) {
        { status = HTTP_STATUS_BAD_REQUEST; /* err preserved */; return false; }
        return false;
    }
    if (dstatus != "active") {
        { status = HTTP_STATUS_FORBIDDEN; err = "开发者已停用，不能发布新版本"; return false; }
        return false;
    }
    if (!can_write) {
        std::string mrole;
        d.db->pluginDevMemberRole(dev_id, actor.id, mrole, err);
        if (mrole.empty()) {
            { status = HTTP_STATUS_FORBIDDEN; err = "不能以该开发者身份发布（非旗下成员）"; return false; }
            return false;
        }
    }
    {
        long long owner = 0;
        bool exists = false;
        if (!d.db->pluginProfileOwner(kind, id, owner, exists)) {
            { status = HTTP_STATUS_INTERNAL_SERVER_ERROR; err = "查询插件归属失败"; return false; }
            return false;
        }
        if (exists && owner > 0 && owner != dev_id) {
            { status = HTTP_STATUS_FORBIDDEN; err = "插件已归属其他开发者（publisher 不一致）"; return false; }
            return false;
        }
    }

    // 版本校验：已发布/曾发布版本不可覆盖；新版本号必须大于已发布最大 SemVer
    std::string cur_state;
    d.db->pluginVersionState(kind, id, version, arch, cur_state);
    bool repo_exists = pluginrepo::exists(d.cfg->file_dir, kind, id, version, arch);
    if (cur_state == "published" || cur_state == "unlisted" || cur_state == "deprecated") {
        { status = HTTP_STATUS_BAD_REQUEST; err = "版本已发布且不可覆盖，请递增版本号: " + version; return false; }
        return false;
    }
    if (cur_state.empty() && repo_exists) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "版本已存在，请递增版本号: " + version; return false; }
        return false;
    }
    std::string max_pub;
    d.db->pluginVersionMaxPublished(kind, id, max_pub);
    int cmp_max = max_pub.empty() ? 1 : pluginplatform::compareSemver(version, max_pub);
    if (!max_pub.empty() && cmp_max < 0) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "新版本号必须大于已发布最大版本 " + max_pub + ": " + version; return false; }
        return false;
    }
    // 同一版本允许按不同架构分别发布（多架构发布同一 SemVer）；仅新版本要求 changelog 变化。
    if (!max_pub.empty() && cmp_max > 0) {
        std::string prev_chg;
        d.db->pluginVersionMaxPublishedChangelog(kind, id, prev_chg);
        if (!prev_chg.empty() && prev_chg == changelog) {
            { status = HTTP_STATUS_BAD_REQUEST; err = "changelog 不得与上一已发布版本完全相同"; return false; }
            return false;
        }
    }
    if (doc.size() > 256 * 1024) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "README.md 超过 256KB"; return false; }
        return false;
    }

    pluginrepo::Pkg p;
    if (!pluginrepo::commit(d.cfg->file_dir, kind, id, version, arch, dir, name,
                            label.empty() ? id : label, description, changelog, doc, mf, p, err)) {
        { status = HTTP_STATUS_BAD_REQUEST; if (err.empty()) err = "入库失败"; return false; }
        return false;
    }
    // 签名：对 tar.gz 包原始字节 Ed25519 签名，写 plugin.sig
    std::string sig_rel;
    {
        size_t slash = p.pkg_rel.find_last_of('/');
        sig_rel = (slash == std::string::npos ? std::string() : p.pkg_rel.substr(0, slash + 1)) +
                  "plugin.sig";
    }
    std::string sig_hex;
    {
        std::string pkg_abs, data;
        if (!adminRepoPath(d.cfg->file_dir, p.pkg_rel, pkg_abs) ||
            !readFileAll(pkg_abs, data, err, 40 * 1024 * 1024)) {
            pluginrepo::remove(d.cfg->file_dir, kind, id, version, arch, err);
            { status = HTTP_STATUS_INTERNAL_SERVER_ERROR; err = "读取插件包失败"; return false; }
            return false;
        }
        if (!pluginsign::signPackage(*d.cfg, data, sig_hex, err)) {
            pluginrepo::remove(d.cfg->file_dir, kind, id, version, arch, err);
            { status = HTTP_STATUS_INTERNAL_SERVER_ERROR; if (err.empty()) err = "插件包签名失败"; return false; }
            return false;
        }
        std::string sig_abs;
        if (!adminRepoPath(d.cfg->file_dir, sig_rel, sig_abs) ||
            !writeFileBytes(sig_abs, sig_hex)) {
            pluginrepo::remove(d.cfg->file_dir, kind, id, version, arch, err);
            { status = HTTP_STATUS_INTERNAL_SERVER_ERROR; err = "写入插件签名失败"; return false; }
            return false;
        }
    }
    bool trusted_direct = dauto != 0 && pluginsvc::loadReviewMode(d) == "trusted";
    bool direct = can_write || actorPermAllowed(actor, "plugin.review") || trusted_direct;
    std::string new_state = direct ? "published" : "pending";
    if (!d.db->pluginVersionSave(kind, id, version, arch, new_state, mf, changelog, p.sha256,
                                 p.pkg_sha256, sig_hex, p.size, p.pkg_size, actor.id, dev_id, err,
                                 ide_project_id, ide_feedback_job_id, ide_verification)) {
        std::string rerr;
        pluginrepo::remove(d.cfg->file_dir, kind, id, version, arch, rerr);
        { status = HTTP_STATUS_BAD_REQUEST; if (err.empty()) err = "保存插件版本失败"; return false; }
        return false;
    }
    if (ide_feedback_job_id > 0) {
        std::string event_err;
        d.db->pluginFeedbackVersionEventAdd(kind, id, version, arch,
                                            new_state == "published" ? "candidate.published" : "candidate.created",
                                            actor.id,
                                            json{{"version", version}, {"arch", arch}, {"state", new_state},
                                                 {"ide_project_id", ide_project_id}, {"job_id", ide_feedback_job_id}},
                                            event_err);
    }
    writeAudit(d, actor.username, "plugin.commit",
               "commit " + kind + "/" + id + " " + version + " " + arch + " publisher=" +
                   publisher + " state=" + new_state + " size=" + std::to_string(p.size));
    json data = versionJson(p);
    data["state"] = new_state;
    data["publisher"] = publisher;
    data["type"] = mf.value("type", std::string());
    data["category"] = mf.value("category", std::string());
    data["developer_id"] = dev_id;
    resp = json{{"ok", true}, {"state", new_state}, {"data", data}}; status = HTTP_STATUS_OK; err.clear(); return true;
}

bool deployCore(const AdminDeps& d, const AdminActor& actor, const json& req, json& resp,
                int& status, std::string& err) {
    resp = json::object();
    status = HTTP_STATUS_OK;
    err.clear();
    std::string action = reqStr(req, "action");
    std::string kind = reqStr(req, "kind");
    if (kind.empty()) kind = "agent";
    if (kind != "agent") {
        { status = HTTP_STATUS_BAD_REQUEST; err = "只有 agent 插件支持设备批量部署；relay/client 请走本机插件入口"; return false; }
        return false;
    }
    std::string id = reqStr(req, "id");
    std::string version = reqStr(req, "version");
    std::string arch = reqStr(req, "arch");
    static const char* kActions[] = {"install", "load", "enable", "unload", "uninstall",
                                     "reload", "delete", "delete_version", "rollback", "activate"};
    bool ok_action = false;
    for (auto* a : kActions)
        if (action == a) ok_action = true;
    if (!ok_action) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "不支持的动作"; return false; }
        return false;
    }
    if (!pluginrepo::validId(id)) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "插件 id 不合法"; return false; }
        return false;
    }
    if (d.cfg->file_dir.empty()) {
        { status = HTTP_STATUS_INTERNAL_SERVER_ERROR; err = "文件仓库没配置"; return false; }
        return false;
    }

    json devs = req.contains("devids") && req["devids"].is_array() ? req["devids"] : json::array();
    if (devs.empty()) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "devids 不能为空"; return false; }
        return false;
    }
    if (devs.size() > 64) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "一次最多 64 台设备"; return false; }
        return false;
    }

    pluginrepo::Pkg pkg;
    bool with_file = (action == "install");
    if (with_file) {
        if (!pluginrepo::find(d.cfg->file_dir, "agent", id, version, arch, pkg, err)) {
            { status = HTTP_STATUS_BAD_REQUEST; /* err preserved */; return false; }
            return false;
        }
        version = pkg.version;
        arch = pkg.arch;
    } else if (version.empty() && (action == "delete_version" || action == "activate")) {
        { status = HTTP_STATUS_BAD_REQUEST; err = "该动作需要指定版本"; return false; }
        return false;
    }
    if (with_file || !version.empty()) {
        pluginsvc::Catalog catalog;
        if (!pluginsvc::loadCatalog(d, catalog, err)) {
            { status = HTTP_STATUS_INTERNAL_SERVER_ERROR; /* err preserved */; return false; }
            return false;
        }
        std::string vstate;
        d.db->pluginVersionState("agent", id, version, arch, vstate);
        if (with_file && vstate != "published" && vstate != "deprecated") {
            { status = HTTP_STATUS_BAD_REQUEST; err = "插件版本未发布，不能部署（当前状态: " +
                            (vstate.empty() ? std::string("未知") : vstate) + "）"; return false; }
            return false;
        }
    }

    std::string batch = AdminDb::randomHex(4);
    long long deadline = AdminDb::nowMs() + 180 * 1000;
    int created = 0;
    json skipped = json::array();
    for (auto& dv : devs) {
        if (!dv.is_string()) continue;
        std::string devid = dv.get<std::string>();
        if (!actorOwnsDevidIn(d, actor, devid)) {
            skipped.push_back(json{{"devid", devid}, {"error", "forbidden"}});
            continue;
        }
        long long tid = 0;
        if (with_file && pkg.pkg_rel.empty()) {
            skipped.push_back(json{{"devid", devid},
                                   {"error", "仓库里缺少该版本的 tar.gz 安装包"}});
            continue;
        }
        std::string file = with_file ? pkg.pkg_rel : std::string();
        long long fsize = with_file ? pkg.pkg_size : 0;
        std::string fsha = with_file ? pkg.pkg_sha256 : std::string();
        std::string stage_sub = "plugins/stage/" + id + "/" + version;
        if (!d.db->pluginInsert(batch, devid, id, version, arch, action, file, fsize, fsha,
                                stage_sub, "", deadline, &tid)) {
            skipped.push_back(json{{"devid", devid}, {"error", "任务写入失败"}});
            continue;
        }
        created++;
    }
    writeAudit(d, actor.username, "plugin.deploy",
               "deploy " + action + " agent/" + id + " " + version + " batch=" + batch +
                   " devices=" + std::to_string(created));
    resp = json{{"ok", true},
                {"data", json{{"batch_id", batch}, {"created", created}, {"skipped", skipped}}}};
    status = HTTP_STATUS_OK;
    err.clear();
    return true;
}

} // namespace pluginpublish

void handlePluginCommit(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    json resp;
    int status = HTTP_STATUS_OK;
    std::string err;
    bool ok = pluginpublish::commitCore(d, actor, reqBodyObj(ctx), resp, status, err);
    if (!ok) {
        if (status == HTTP_STATUS_OK) status = HTTP_STATUS_BAD_REQUEST;
        ctx->response->status_code = (http_status)status;
        ctx->send(json{{"error", err.empty() ? std::string("commit failed") : err}}.dump());
        return;
    }
    ctx->response->status_code = (http_status)status;
    ctx->send(resp.dump());
}

void handlePluginDeploy(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor actor = currentActorSnapshot();
    json resp;
    int status = HTTP_STATUS_OK;
    std::string err;
    bool ok = pluginpublish::deployCore(d, actor, reqBodyObj(ctx), resp, status, err);
    if (!ok) {
        if (status == HTTP_STATUS_OK) status = HTTP_STATUS_BAD_REQUEST;
        ctx->response->status_code = (http_status)status;
        ctx->send(json{{"error", err.empty() ? std::string("deploy failed") : err}}.dump());
        return;
    }
    ctx->response->status_code = (http_status)status;
    ctx->send(resp.dump());
}

void handlePluginJobs(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string batch = ctx->param("batch");
    std::string out;
    if (!d.db->pluginJobs(batch, std::vector<std::string>(), out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询失败");
        return;
    }
    if (devScopeRestricted()) {
        json j = json::parse(out, nullptr, false);
        if (j.is_object()) {
            json items = json::array();
            json summary = json::object();
            for (auto& it : j.value("items", json::array())) {
                std::string dev = it.value("devid", std::string());
                if (!ownsDevidIn(d, dev)) continue;
                std::string st = it.value("status", std::string());
                summary[st] = summary.value(st, 0) + 1;
                items.push_back(it);
            }
            out = json{{"items", items}, {"summary", summary}}.dump();
        }
    }
    ctx->send(out);
}

void handlePluginJobCancel(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    if (!d.db->taskSetCanceled(id, "canceled by user")) {
        apiBad(ctx, "取消失败（任务可能已结束）");
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.write",
               "cancel job " + std::to_string(id));
    apiJson(ctx, json{{"ok", true}});
}

// GET /api/v1/plugins/signing-key —— relay 的插件签名公钥（PEM），排障与设备手动登记用
void handlePluginSigningKey(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string pub, err;
    if (!pluginsign::publicKey(*d.cfg, pub, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "读取签名公钥失败" : err);
        return;
    }
    apiJson(ctx, json{{"public_key", pub}});
}

// POST /api/v1/plugins/metric —— 上报插件安装结果（client 本地安装成功后回调）
void handlePluginMetricReport(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string kind = reqStr(req, "kind");
    std::string id = reqStr(req, "id");
    std::string event = reqStr(req, "event");
    if (kind.empty()) kind = "client";
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    if (event != "install" && event != "install_fail") {
        apiBad(ctx, "event 只能是 install/install_fail");
        return;
    }
    if (!d.db->pluginRecordMetric(kind, id, event)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "记录指标失败");
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.metric",
               kind + "/" + id + " " + event);
    apiJson(ctx, json{{"ok", true}});
}

// ---- 路由注册（与 handler 同一文件）----
void AdminServer::registerPluginRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins", ::handlePluginRepoList);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/jobs", ::handlePluginJobs);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/signing-key", ::handlePluginSigningKey);
    onRoute(d, "plugin.read", "POST", "/api/v1/plugins/metric", ::handlePluginMetricReport);
    // 静态子路由必须注册在 /:kind/:id 之前
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/:kind/:id", ::handlePluginRepoGet);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/:kind/:id/doc", ::handlePluginRepoDoc);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/:kind/:id/download",
            ::handlePluginRepoDownload);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugins/commit",
            ::handlePluginCommit);
    onRoleRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugins/upload/:name",
                ::handlePluginUpload);
    onRouteAsync(d, "plugin.publish|plugin.write", "GET", "/api/v1/plugins/upload-status/:name",
                 ::handlePluginUploadStatus);
    onRoute(d, "plugin.write", "DELETE", "/api/v1/plugins/:kind/:id", ::handlePluginRepoDelete);
    onRoute(d, "plugin.write", "POST", "/api/v1/plugins/deploy", ::handlePluginDeploy);
    onRoute(d, "plugin.write", "POST", "/api/v1/plugins/jobs/:id/cancel", ::handlePluginJobCancel);
}

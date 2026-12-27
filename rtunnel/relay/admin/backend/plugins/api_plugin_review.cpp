// 插件开放平台：审核队列、通过/驳回与上下架/废弃状态流转。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_service.hpp"

#include "cpputil/json.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::string js(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}

long long ji(const json& j, const char* k, long long def = 0) {
    if (!j.is_object() || !j.contains(k) || !j[k].is_number()) return def;
    return j[k].is_number_integer() ? j[k].get<long long>() : (long long)j[k].get<double>();
}

bool reviewerPerm(const AdminDeps& d) {
    return hasPermIn(d, "plugin.review") || hasPermIn(d, "plugin.write");
}

void handleReviewQueue(const AdminDeps& d, const HttpContextPtr& ctx) {
    bool reviewer = reviewerPerm(d);
    bool mine = ctx->param("mine") == "1";
    if (!reviewer && !mine) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 plugin.review 权限");
        return;
    }
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    auto scope = pluginsvc::actorScope(d);
    std::string state = ctx->param("state");
    if (state.empty()) state = "pending";
    std::string kind = ctx->param("kind");
    std::string publisher = ctx->param("publisher");
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 20;
    if (page_size > 100) page_size = 100;
    std::map<long long, std::string> uname_cache;
    auto unameOf = [&](long long uid) {
        if (uid <= 0) return std::string();
        auto it = uname_cache.find(uid);
        if (it != uname_cache.end()) return it->second;
        DbUser u;
        std::string n;
        if (d.db->findUserById(uid, u)) n = u.username;
        uname_cache[uid] = n;
        return n;
    };
    std::vector<json> items;
    for (auto& kv : catalog.profiles) {
        const json& p = kv.second;
        std::string k = js(p, "kind"), pid = js(p, "plugin_id");
        if (!kind.empty() && k != kind) continue;
        long long dev_id = ji(p, "developer_id");
        bool own = scope.inDev(dev_id);
        if (mine && !own) continue;
        if (!publisher.empty()) {
            const json* dev = pluginsvc::findDev(catalog, dev_id);
            if (!dev || js(*dev, "devkey") != publisher) continue;
        }
        auto vit = catalog.versions.find(pluginsvc::pluginKey(k, pid));
        if (vit == catalog.versions.end()) continue;
        for (auto& v : vit->second) {
            std::string vst = js(v, "state", "pending");
            if (state != "all" && vst != state) continue;
            if (!reviewer && mine && vst != "pending" && vst != "rejected" && vst != "published" &&
                vst != "unlisted" && vst != "deprecated")
                continue;
            json it;
            it["kind"] = k;
            it["plugin_id"] = pid;
            it["id"] = pid;
            it["version"] = js(v, "version");
            it["arch"] = js(v, "arch");
            it["state"] = vst;
            it["changelog"] = js(v, "changelog");
            if (v.contains("meta")) it["meta"] = v["meta"];
            it["sha256"] = js(v, "sha256");
            it["size"] = ji(v, "size");
            it["pkg_size"] = ji(v, "pkg_size");
            it["submitted_by"] = ji(v, "submitted_by");
            it["submitted_ms"] = ji(v, "submitted_ms");
            it["username"] = unameOf(ji(v, "submitted_by"));
            it["reviewed_by"] = ji(v, "reviewed_by");
            it["reviewed_ms"] = ji(v, "reviewed_ms");
            it["reject_reason"] = js(v, "reject_reason");
            it["published_ms"] = ji(v, "published_ms");
            const json* dev = pluginsvc::findDev(catalog, dev_id);
            if (dev)
                it["developer"] = json{{"id", dev_id}, {"devkey", js(*dev, "devkey")},
                                       {"name", js(*dev, "name")}};
            it["name"] = pluginsvc::profileText(catalog, k, pid, "name", pid);
            it["type"] = js(p, "type");
            it["category"] = js(p, "category");
            if (p.contains("tags")) it["tags"] = p["tags"];
            items.push_back(it);
        }
    }
    std::sort(items.begin(), items.end(), [](const json& a, const json& b) {
        long long sa = a.value("submitted_ms", 0LL), sb = b.value("submitted_ms", 0LL);
        if (sa != sb) return sa > sb;
        std::string ka = a.value("kind", std::string()) + "/" + a.value("plugin_id", std::string()) +
                         "/" + a.value("version", std::string()) + "/" +
                         a.value("arch", std::string());
        std::string kb = b.value("kind", std::string()) + "/" + b.value("plugin_id", std::string()) +
                         "/" + b.value("version", std::string()) + "/" +
                         b.value("arch", std::string());
        return ka < kb;
    });
    int total = (int)items.size();
    json page_items = json::array();
    int start = (page - 1) * page_size;
    for (int i = start; i < total && i < start + page_size; ++i) page_items.push_back(items[i]);
    apiJson(ctx, json{{"items", page_items}, {"total", total}, {"page", page},
                      {"page_size", page_size}, {"state", state}});
}

bool selfReviewDenied(const AdminDeps& d, const pluginsvc::Catalog& c, const std::string& kind,
                      const std::string& id, const AdminActor& a, std::string& why) {
    const json* p = pluginsvc::findProfile(c, kind, id);
    if (!p) return false;
    if (hasPermIn(d, "plugin.write")) return false;
    long long dev_id = ji(*p, "developer_id");
    if (dev_id <= 0 || a.id <= 0) return false;
    std::string role, err;
    d.db->pluginDevMemberRole(dev_id, a.id, role, err);
    if (!role.empty()) {
        why = "不能审核自己发布/所属开发者的插件";
        return true;
    }
    return false;
}

void handleReviewApprove(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(id) || version.empty()) {
        apiBad(ctx, "kind/id/version 不合法");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string arch = reqStr(req, "arch");
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    AdminActor a = currentActorSnapshot();
    std::string why;
    if (selfReviewDenied(d, catalog, kind, id, a, why)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, why);
        return;
    }
    int changed = 0;
    if (!d.db->pluginVersionSetState(kind, id, version, arch, "published", a.id, "", false, changed,
                                     err)) {
        apiBad(ctx, err.empty() ? "审核通过失败" : err);
        return;
    }
    {
        std::string event_err;
        d.db->pluginFeedbackVersionEventAdd(kind, id, version, arch, "candidate.approved", a.id,
                                            json{{"version", version}, {"arch", arch}, {"changed", changed}}, event_err);
    }
    writeAudit(d, a.username, "plugin.review.approve",
               "approve " + kind + "/" + id + " " + version +
                   (arch.empty() ? " (all arch)" : " " + arch) + " changed=" +
                   std::to_string(changed));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"state", "published"}, {"changed", changed}}}});
}

void handleReviewReject(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(id) || version.empty()) {
        apiBad(ctx, "kind/id/version 不合法");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string arch = reqStr(req, "arch");
    std::string reason = reqStr(req, "reason");
    if (reason.empty() || reason.size() > 500) {
        apiBad(ctx, "驳回必须填写原因（<=500 字）");
        return;
    }
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    AdminActor a = currentActorSnapshot();
    std::string why;
    if (selfReviewDenied(d, catalog, kind, id, a, why)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, why);
        return;
    }
    int changed = 0;
    if (!d.db->pluginVersionSetState(kind, id, version, arch, "rejected", a.id, reason, false,
                                     changed, err)) {
        apiBad(ctx, err.empty() ? "驳回失败" : err);
        return;
    }
    {
        std::string event_err;
        d.db->pluginFeedbackVersionEventAdd(kind, id, version, arch, "candidate.rejected", a.id,
                                            json{{"version", version}, {"arch", arch}, {"changed", changed}, {"reason", reason}}, event_err);
    }
    writeAudit(d, a.username, "plugin.review.reject",
               "reject " + kind + "/" + id + " " + version + " reason=" + reason);
    apiJson(ctx, json{{"ok", true}, {"data", json{{"state", "rejected"}, {"changed", changed}}}});
}

void handlePluginState(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string state = reqStr(req, "state");
    std::string version = reqStr(req, "version");
    std::string arch = reqStr(req, "arch");
    if (state != "published" && state != "unlisted" && state != "deprecated") {
        apiBad(ctx, "state 只能是 published/unlisted/deprecated");
        return;
    }
    AdminActor a = currentActorSnapshot();
    bool whole = version.empty();
    if (!hasPermIn(d, "plugin.write") && hasPermIn(d, "plugin.review")) {
        pluginsvc::Catalog catalog;
        std::string err;
        if (!pluginsvc::loadCatalog(d, catalog, err)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
            return;
        }
        std::string why;
        if (selfReviewDenied(d, catalog, kind, id, a, why)) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, why);
            return;
        }
    }
    int changed = 0;
    std::string err;
    if (!d.db->pluginVersionSetState(kind, id, version, arch, state, a.id, "", whole, changed,
                                     err)) {
        apiBad(ctx, err.empty() ? "状态切换失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.review.state",
               "state " + kind + "/" + id + " -> " + state +
                   (whole ? " (whole plugin)" : " " + version + " " + arch) + " changed=" +
                   std::to_string(changed));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"state", state}, {"changed", changed}}}});
}

} // namespace

void AdminServer::registerPluginReviewRoutes() {
    AdminDeps d = deps();
    // queue 必须注册在 /api/v1/plugins/:kind/:id 之前
    onRoute(d, "auth", "GET", "/api/v1/plugins/review/queue", ::handleReviewQueue);
    onRoute(d, "plugin.review|plugin.write", "POST",
            "/api/v1/plugins/review/:kind/:id/:version/approve", ::handleReviewApprove);
    onRoute(d, "plugin.review|plugin.write", "POST",
            "/api/v1/plugins/review/:kind/:id/:version/reject", ::handleReviewReject);
    onRoute(d, "plugin.review|plugin.write", "POST", "/api/v1/plugins/:kind/:id/state",
            ::handlePluginState);
}

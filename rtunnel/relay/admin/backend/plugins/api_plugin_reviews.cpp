// 插件开放平台：评分与评论（列表/提交/删除本人/管理员隐藏）。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_repo.hpp"
#include "plugins/plugin_service.hpp"

#include "cpputil/json.hpp"

#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <string>

using nlohmann::json;

namespace {

bool validPluginTarget(const std::string& kind, const std::string& id) {
    return pluginrepo::validKind(kind) && pluginrepo::validId(id);
}

// 评分防刷：同一账号对同一插件一小时内最多写 20 次（进程内节流；重启清零）
bool rateLimited(long long uid, const std::string& kind, const std::string& id) {
    static std::mutex mu;
    static std::map<std::string, std::deque<long long>> hist;
    long long now = AdminDb::nowMs();
    std::lock_guard<std::mutex> lk(mu);
    std::string key = std::to_string(uid) + "|" + kind + "|" + id;
    auto& dq = hist[key];
    while (!dq.empty() && dq.front() < now - 3600 * 1000) dq.pop_front();
    if (dq.size() >= 20) return true;
    dq.push_back(now);
    return false;
}

bool loginAccountOnly(const AdminActor& a) {
    // 仅管理台已登录账号：拒绝 rtk 接入账号与 atk API Token
    if (a.id <= 0) return false;
    if (a.is_client) return false;
    if (a.token_id > 0) return false;
    return true;
}

void handleReviewsList(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    if (!hasPermIn(d, "plugin.read")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 plugin.read 权限");
        return;
    }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 20;
    if (page_size > 50) page_size = 50;
    AdminActor a = currentActorSnapshot();
    bool include_hidden = hasPermIn(d, "plugin.review") || hasPermIn(d, "plugin.write");
    std::string out;
    const long long review_id = atoll(ctx->param("review_id").c_str());
    if (!d.db->pluginReviewsList(kind, id, page, page_size, include_hidden, a.id, out, review_id)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询评论失败");
        return;
    }
    auto result = json::parse(out, nullptr, false);
    if (!result.is_object()) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "评论数据损坏");
        return;
    }
    apiJson(ctx, result);
}

void handleFeedbackProjects(const AdminDeps& d, const HttpContextPtr& ctx) {
    const auto kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) { apiBad(ctx, "kind/id 不合法"); return; }
    const auto a = currentActorSnapshot();
    const bool manage = hasPermIn(d, "plugin.write");
    long long developer = 0;
    bool exists = false;
    if (!d.db->pluginProfileOwner(kind, id, developer, exists)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询插件归属失败");
        return;
    }
    if (!exists) { apiNotFound(ctx, "插件不存在"); return; }
    std::string role, err;
    if (!manage && (developer <= 0 || !d.db->pluginDevMemberRole(developer, a.id, role, err) || role.empty())) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只能采纳所属插件的反馈");
        return;
    }
    json projects;
    if (!d.db->pluginIdeFeedbackProjects(kind, id, manage ? 0 : a.id, a.id, a.token_id, projects)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询插件 IDE 项目失败");
        return;
    }
    for (auto& p : projects)
        if (p.contains("session_target") && !ownsDevidIn(d, reqStr(p["session_target"], "devid")))
            p.erase("session_target");
    apiJson(ctx, json{{"ok", true}, {"data", projects}});
}

void handleReviewUpsert(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    AdminActor a = currentActorSnapshot();
    if (!loginAccountOnly(a)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有已登录管理台账号可以评分（不支持接入账号或 API Token）");
        return;
    }
    if (!hasPermIn(d, "plugin.read")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "需要 plugin.read 权限");
        return;
    }
    json req = reqBodyObj(ctx);
    int score = (int)reqInt(req, "score", 0);
    std::string content = reqStr(req, "content");
    std::string version = reqStr(req, "version");
    if (score < 1 || score > 5) {
        apiBad(ctx, "评分必须是 1-5 星");
        return;
    }
    if (content.size() > 1000) {
        apiBad(ctx, "评论内容最多 1000 字");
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
    std::string state = p->value("state", std::string("published"));
    if (state != "published") {
        apiBad(ctx, "只能评价已发布的插件");
        return;
    }
    if (rateLimited(a.id, kind, id)) {
        apiError(ctx, HTTP_STATUS_TOO_MANY_REQUESTS, "操作过于频繁，请稍后再试");
        return;
    }
    if (!d.db->pluginReviewUpsert(kind, id, a.id, a.username, score, content, version, err)) {
        apiBad(ctx, err.empty() ? "写入评分失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.review.rate",
               "rate " + kind + "/" + id + " score=" + std::to_string(score));
    std::string out;
    json resp = json{{"ok", true}};
    if (d.db->pluginReviewsList(kind, id, 1, 20, false, a.id, out)) {
        json j = json::parse(out, nullptr, false);
        if (j.is_object()) {
            resp["data"] = j;
            resp["summary"] = j.value("summary", json::object());
            resp["mine"] = j.contains("mine") ? j["mine"] : json(nullptr);
        }
    }
    apiJson(ctx, resp);
}

void handleReviewDeleteMine(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!validPluginTarget(kind, id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    AdminActor a = currentActorSnapshot();
    if (!loginAccountOnly(a)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有已登录管理台账号可以删除评分");
        return;
    }
    std::string err;
    if (!d.db->pluginReviewDeleteMine(kind, id, a.id, err)) {
        apiBad(ctx, err.empty() ? "删除评分失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.review.delete", "delete mine " + kind + "/" + id);
    apiJson(ctx, json{{"ok", true}});
}

void handleReviewSetStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    long long rid = atoll(ctx->param("review_id").c_str());
    if (!validPluginTarget(kind, id) || rid <= 0) {
        apiBad(ctx, "参数不合法");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string status = reqStr(req, "status");
    if (status != "visible" && status != "hidden") {
        apiBad(ctx, "status 只能是 visible/hidden");
        return;
    }
    std::string err;
    if (!d.db->pluginReviewSetStatus(kind, id, rid, status, err)) {
        apiBad(ctx, err.empty() ? "更新评论状态失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.review.moderate",
               "review " + std::to_string(rid) + " " + kind + "/" + id + " -> " + status);
    apiJson(ctx, json{{"ok", true}});
}

} // namespace

void AdminServer::registerPluginReviewsRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.publish|plugin.write", "GET", "/api/v1/plugins/:kind/:id/feedback-projects",
            ::handleFeedbackProjects);
    onRoute(d, "auth", "GET", "/api/v1/plugins/:kind/:id/reviews", ::handleReviewsList);
    onRoute(d, "auth", "POST", "/api/v1/plugins/:kind/:id/reviews", ::handleReviewUpsert);
    onRoute(d, "auth", "DELETE", "/api/v1/plugins/:kind/:id/reviews/mine",
            ::handleReviewDeleteMine);
    onRoute(d, "plugin.review|plugin.write", "PATCH",
            "/api/v1/plugins/:kind/:id/reviews/:review_id", ::handleReviewSetStatus);
}

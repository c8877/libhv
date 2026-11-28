// 管理台账号 API Token（atk-）API。
// 归属账号沿用 users 表；设备范围通过权限组绑定（perm_group_members.subject_type='atk'）。
#include "admin_server.hpp"
#include "api_reply.hpp"
#include "cpputil/json.hpp"

#include <cstdlib>

using nlohmann::json;

namespace {

// 不能拿 API Token 再去管理 Token，避免凭据自我复制
bool viaToken(const AdminActor& a) { return a.token_id > 0; }

bool canTouch(const AdminActor& a, long long owner_id) {
    if (viaToken(a)) return false;
    if (a.role == "admin") return true;
    return a.id == owner_id;   // manager 只能管理自己的 Token
}

long long expiresFrom(const json& req, long long fallback) {
    if (req.contains("expires_at_ms") && req["expires_at_ms"].is_number())
        return req["expires_at_ms"].get<long long>();
    if (req.contains("expires_in_days") && req["expires_in_days"].is_number()) {
        long long days = req["expires_in_days"].get<long long>();
        return days > 0 ? AdminDb::nowMs() + days * 86400000LL : 0;
    }
    return fallback;
}

} // namespace

static void handleAdminTokens(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    if (viaToken(actor)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "API Token 不能管理 Token"); return; }
    long long uid = actor.role == "admin" ? 0 : actor.id;
    std::string out;
    if (!d.db->adminTokenList(uid, ctx->param("q"), out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    ctx->send(out);
}


static void handleAdminTokenCreate(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    if (viaToken(actor)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "API Token 不能创建 Token"); return; }
    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }

    long long target = req.value("user_id", 0LL);
    if (target <= 0) target = actor.id;
    DbUser u;
    if (!d.db->findUserById(target, u)) { apiNotFound(ctx, "账号不存在"); return; }
    // Token 继承归属账号权限：替别人签发要求目标当前权限在自己范围内
    if (target != actor.id) {
        DbPermScope ts;
        d.db->permScopeOfUser(target, ts);
        std::string why = manageDeniedIn(d, ts);
        if (!why.empty()) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "不能为权限高于你的账号创建 Token");
            return;
        }
    }

    DbTokenSpec spec;
    spec.name = req.value("name", "");
    spec.expires_at_ms = expiresFrom(req, 0);
    std::string plain, out, err;
    if (!d.db->adminTokenCreate(target, u.username, spec, actor.username,
                              d.settings->intOf("admin_token.max_per_user", 20), plain, out, err)) {
        apiBad(ctx, err);
        return;
    }
    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) j = json::object();
    writeAudit(d, actor.username, "admin_token.create",
          "user=" + u.username + " name=" + spec.name + " prefix=" + j.value("token_prefix", ""));
    j["token"] = plain;   // 仅此一次返回明文
    ctx->send(j.dump());
}


void AdminServer::kickDevicesOfDtk(long long dtk_id) { kickDevicesOfDtkIn(deps(), dtk_id); }

static void handleAdminTokenUpdate(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    DbTokenSpec spec;
    long long owner = 0;
    std::string uname, status, err;
    if (!d.db->adminTokenSpec(id, spec, owner, uname, &status, err)) { apiNotFound(ctx, err); return; }
    if (!canTouch(actor, owner)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权管理该 Token"); return; }
    if (status == "revoked") { apiBad(ctx, "Token 已吊销，只能轮换或删除"); return; }

    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }
    if (req.contains("name") && req["name"].is_string()) spec.name = req["name"].get<std::string>();
    spec.expires_at_ms = expiresFrom(req, spec.expires_at_ms);
    if (req.contains("status") && req["status"].is_string()) {
        std::string s = req["status"].get<std::string>();
        if (s != "active" && s != "disabled") { apiBad(ctx, "bad status"); return; }
        status = s;
    }
    if (!d.db->adminTokenUpdate(id, spec, status, err)) { apiNotFound(ctx, err); return; }
    // 停用的令牌不能再维持已经打开的管理台 WS
    if (status != "active") d.console_ws->kickToken(id, "token disabled");
    if (status != "active") kickDevicesOfDtkIn(d, id);
    writeAudit(d, actor.username, "admin_token.update", "user=" + uname + " id=" + std::to_string(id) +
          " status=" + status);
    ctx->send("{\"ok\":true}");
}


static void handleAdminTokenRotate(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    DbTokenSpec spec;
    long long owner = 0;
    std::string uname, status, err;
    if (!d.db->adminTokenSpec(id, spec, owner, uname, &status, err)) { apiNotFound(ctx, err); return; }
    if (!canTouch(actor, owner)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权管理该 Token"); return; }
    if (status == "revoked") { apiBad(ctx, "Token 已吊销，不能轮换"); return; }

    std::string plain, out;
    if (!d.db->adminTokenRotate(id, plain, out, err)) { apiNotFound(ctx, err); return; }
    d.console_ws->kickToken(id, "token rotated");   // 旧明文已失效
    kickDevicesOfDtkIn(d, id);                        // 设备上的旧 dtk 同时失效
    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) j = json::object();
    writeAudit(d, actor.username, "admin_token.rotate",
          "user=" + uname + " id=" + std::to_string(id) + " prefix=" + j.value("token_prefix", ""));
    j["token"] = plain;
    ctx->send(j.dump());
}


static void handleAdminTokenDelete(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    DbTokenSpec spec;
    long long owner = 0;
    std::string uname, status, err;
    if (!d.db->adminTokenSpec(id, spec, owner, uname, &status, err)) { apiNotFound(ctx, err); return; }
    if (!canTouch(actor, owner)) { apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权管理该 Token"); return; }
    kickDevicesOfDtkIn(d, id);   // 设备令牌：先踢掉在线设备，再删记录
    if (!d.db->adminTokenDelete(id, err)) { apiNotFound(ctx, err); return; }
    d.console_ws->kickToken(id, "token revoked");
    writeAudit(d, actor.username, "admin_token.revoke", "user=" + uname + " id=" + std::to_string(id));
    ctx->send("{\"ok\":true}");
}



// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerAdminTokenRoutes() {
    AdminDeps d = deps();
    // 管理台账号 API Token（atk-）
    d.service->Handle("GET", "/api/v1/admin-tokens", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "token.read", role); if (rc) return rc;
        handleAdminTokens(d, ctx, currentActorSnapshot());
        return (int)ctx->response->status_code;
    });
    d.service->Handle("POST", "/api/v1/admin-tokens", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "token.write", role); if (rc) return rc;
        handleAdminTokenCreate(d, ctx, currentActorSnapshot());
        return (int)ctx->response->status_code;
    });
    d.service->Handle("PUT", "/api/v1/admin-tokens/:id", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "token.write", role); if (rc) return rc;
        handleAdminTokenUpdate(d, ctx, currentActorSnapshot());
        return (int)ctx->response->status_code;
    });
    d.service->Handle("POST", "/api/v1/admin-tokens/:id/rotate", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "token.write", role); if (rc) return rc;
        handleAdminTokenRotate(d, ctx, currentActorSnapshot());
        return (int)ctx->response->status_code;
    });
    d.service->Handle("DELETE", "/api/v1/admin-tokens/:id", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "token.write", role); if (rc) return rc;
        handleAdminTokenDelete(d, ctx, currentActorSnapshot());
        return (int)ctx->response->status_code;
    });
}

// 接入账号与 Token API
#include "admin_server.hpp"
#include "api_reply.hpp"
#include "common/token_util.hpp"
#include "cpputil/json.hpp"

#include <cstdlib>

using nlohmann::json;

extern thread_local AdminActor tl_actor;

namespace {
// 从请求体读取 token 限额；缺省字段保留 def
DbTokenSpec specFromJson(const json& req, DbTokenSpec def) {
    if (!req.is_object()) return def;
    if (req.contains("name") && req["name"].is_string()) def.name = req["name"].get<std::string>();
    if (req.contains("expires_at_ms") && req["expires_at_ms"].is_number())
        def.expires_at_ms = req["expires_at_ms"].get<long long>();
    if (req.contains("expires_in_days") && req["expires_in_days"].is_number()) {
        long long days = req["expires_in_days"].get<long long>();
        def.expires_at_ms = days > 0 ? AdminDb::nowMs() + days * 86400000LL : 0;
    }
    if (req.contains("quota_gb") && req["quota_gb"].is_number()) {
        def.quota_bytes = (long long)(req["quota_gb"].get<double>() * 1024.0 * 1024.0 * 1024.0);
    }
    if (req.contains("quota_bytes") && req["quota_bytes"].is_number())
        def.quota_bytes = req["quota_bytes"].get<long long>();
    if (req.contains("quota_period") && req["quota_period"].is_string())
        def.quota_period = req["quota_period"].get<std::string>();
    if (req.contains("rate_per_min") && req["rate_per_min"].is_number())
        def.rate_per_min = req["rate_per_min"].get<int>();
    if (req.contains("burst") && req["burst"].is_number())
        def.burst = req["burst"].get<int>();
    if (req.contains("max_sessions") && req["max_sessions"].is_number())
        def.max_sessions = req["max_sessions"].get<int>();
    if (req.contains("rate_kbps") && req["rate_kbps"].is_number())
        def.rate_kbps = req["rate_kbps"].get<int>();
    if (req.contains("quota_action") && req["quota_action"].is_string())
        def.quota_action = req["quota_action"].get<std::string>();
    return def;
}
} // namespace

static void handleClientAccounts(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string q = ctx->param("q");
    std::string out;
    if (!d.db->clientAccountList(q, out)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db error\"}");
        return;
    }
    if (tl_actor.is_client) {
        // 接入令牌只看得到同租户账号
        json arr = json::parse(out, nullptr, false);
        if (!arr.is_discarded() && arr.is_array()) {
            json keep = json::array();
            for (auto& a : arr)
                if (a.value("tenant_id", (long long)1) == tl_actor.tenant_id) keep.push_back(a);
            ctx->send(keep.dump());
            return;
        }
    }
    ctx->send(out);
}


static void handleClientAccountGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string td = accountTenantDeniedIn(d, id);
    if (!td.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, td); return; }
    std::string out, err;
    if (!d.db->clientAccountGet(id, out, err)) { apiNotFound(ctx, err); return; }
    ctx->send(out);
}


static void handleClientAccountCreate(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }
    std::string username = req.value("username", "");
    long long tenant_id = req.value("tenant_id", (long long)1);
    // 接入令牌只能在自租户内建账号，不能通过 tenant_id 跳到别的租户
    if (tl_actor.is_client) tenant_id = tl_actor.tenant_id;
    if (!d.db->tenantExists(tenant_id)) { apiBad(ctx, "租户不存在"); return; }
    long long id = 0;
    std::string err;
    if (!d.db->clientAccountCreate(username, req.value("display_name", ""), req.value("note", ""),
                                 tenant_id, role, id, err)) {
        apiBad(ctx, err);
        return;
    }
    writeAudit(d, role, "client_account.create", username);
    refreshTokenCacheIn(d);
    refreshGroupAclIn(d);
    json out; out["id"] = id; out["username"] = username;
    ctx->send(out.dump());
}


static void handleClientAccountUpdate(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long id = atoll(ctx->param("id").c_str());
    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }
    std::string denied = accountTenantDeniedIn(d, id);
    if (denied.empty()) denied = currentActorSnapshot().super ? std::string() : accountDeniedIn(d, id);
    if (!denied.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, denied); return; }
    std::string username, cur_status = "active";
    long long cur_tenant = 1;
    {
        std::string aj, aerr;
        if (d.db->clientAccountGet(id, aj, aerr)) {
            auto a = json::parse(aj, nullptr, false);
            if (!a.is_discarded()) {
                username = a.value("username", std::string());
                cur_status = a.value("status", std::string("active"));
                cur_tenant = a.value("tenant_id", (long long)1);
            }
        }
    }
    // 未显式传 status 时保持原状态，避免改备注把停用账号放回来
    std::string status = cur_status;
    if (req.contains("status") && req["status"].is_string()) status = req["status"].get<std::string>();
    long long tenant_id = req.value("tenant_id", cur_tenant);
    if (tl_actor.is_client) tenant_id = tl_actor.tenant_id;
    if (!d.db->tenantExists(tenant_id)) { apiBad(ctx, "租户不存在"); return; }
    std::string err;
    if (!d.db->clientAccountUpdate(id, req.value("display_name", ""), req.value("note", ""), status,
                                 tenant_id, err)) {
        apiNotFound(ctx, err);
        return;
    }
    writeAudit(d, role, "client_account.update", std::to_string(id) + " status=" + status);
    refreshTokenCacheIn(d);
    refreshGroupAclIn(d);
    if (status != "active" && !username.empty())
        kickClientsIn(d, {username}, -1, "account disabled");
    ctx->send("{\"ok\":true}");
}


static void handleClientAccountDelete(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long id = atoll(ctx->param("id").c_str());
    std::string denied = accountTenantDeniedIn(d, id);
    if (denied.empty()) denied = currentActorSnapshot().super ? std::string() : accountDeniedIn(d, id);
    if (!denied.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, denied); return; }
    std::string username;
    {
        std::string aj, aerr;
        if (d.db->clientAccountGet(id, aj, aerr)) {
            auto a = json::parse(aj, nullptr, false);
            if (!a.is_discarded()) username = a.value("username", std::string());
        }
    }
    std::string err;
    if (!d.db->clientAccountDelete(id, err)) { apiNotFound(ctx, err); return; }
    writeAudit(d, role, "client_account.delete", std::to_string(id));
    refreshTokenCacheIn(d);
    refreshGroupAclIn(d);
    if (!username.empty()) kickClientsIn(d, {username}, -1, "account deleted");
    ctx->send("{\"ok\":true}");
}


static void handleClientAccountKick(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long id = atoll(ctx->param("id").c_str());
    std::string denied = accountTenantDeniedIn(d, id);
    if (denied.empty()) denied = currentActorSnapshot().super ? std::string() : accountDeniedIn(d, id);
    if (!denied.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, denied); return; }
    std::string aj, err;
    if (!d.db->clientAccountGet(id, aj, err)) { apiNotFound(ctx, err); return; }
    auto a = json::parse(aj, nullptr, false);
    std::string username = a.is_discarded() ? "" : a.value("username", std::string());
    if (username.empty()) { apiBad(ctx, "account not found"); return; }
    int n = kickClientsIn(d, {username}, -1, "manual kick");
    writeAudit(d, role, "client_account.kick", username + " closed=" + std::to_string(n));
    json out;
    out["ok"] = true;
    out["closed"] = n;
    ctx->send(out.dump());
}


static void handleClientTokens(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string td = accountTenantDeniedIn(d, id);
    if (!td.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, td); return; }
    std::string out, err;
    if (!d.db->clientTokenList(id, out, err)) { apiBad(ctx, err); return; }
    ctx->send(out);
}


static void handleClientTokenCreate(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long account_id = atoll(ctx->param("id").c_str());
    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }
    // 令牌继承归属账号的权限：账号超出自己范围就不能给它签令牌
    std::string denied = accountTenantDeniedIn(d, account_id);
    if (denied.empty()) denied = currentActorSnapshot().super ? std::string() : accountDeniedIn(d, account_id);
    if (!denied.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, denied); return; }
    DbTokenSpec spec = specFromJson(req, DbTokenSpec{});
    std::string plain, out, err;
    if (!d.db->clientTokenCreate(account_id, spec, role, d.settings->intOf("token.max_per_account", 20),
                               plain, out, err)) {
        apiBad(ctx, err);
        return;
    }
    writeAudit(d, role, "client_token.create", "account=" + std::to_string(account_id) +
          " name=" + spec.name);
    refreshTokenCacheIn(d);
    refreshGroupAclIn(d);
    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) j = json::object();
    j["token"] = plain;   // 仅此一次返回明文
    ctx->send(j.dump());
}


static void handleClientTokenUpdate(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long id = atoll(ctx->param("id").c_str());
    json req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) { apiBad(ctx, "bad json"); return; }
    // 更新时未提供的字段保持原值：先读当前值
    DbTokenSpec spec;
    long long account_id = 0;
    std::string status, err;
    if (!d.db->clientTokenSpec(id, spec, account_id, &status, err)) { apiNotFound(ctx, err); return; }
    std::string denied = accountTenantDeniedIn(d, account_id);
    if (denied.empty()) denied = currentActorSnapshot().super ? std::string() : accountDeniedIn(d, account_id);
    if (!denied.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, denied); return; }
    spec = specFromJson(req, spec);
    // 未显式传 status 时保持原状态，避免改限额时把停用的 Token 意外启用
    if (req.contains("status") && req["status"].is_string()) status = req["status"].get<std::string>();
    if (!d.db->clientTokenUpdate(id, spec, status, err)) { apiNotFound(ctx, err); return; }
    writeAudit(d, role, "client_token.update", std::to_string(id) + " status=" + status);
    refreshTokenCacheIn(d);
    refreshGroupAclIn(d);
    // 令牌状态或权限组可能已变：已有会话必须重新认证
    kickClientsIn(d, {}, id, "token updated");
    ctx->send("{\"ok\":true}");
}


static void handleClientTokenRotate(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long id = atoll(ctx->param("id").c_str());
    DbTokenSpec spec;
    long long account_id = 0;
    std::string err;
    if (!d.db->clientTokenSpec(id, spec, account_id, nullptr, err)) { apiNotFound(ctx, err); return; }
    // 轮换会返回新明文，等价于重新签发：同样要求归属账号在自己范围内
    std::string denied = accountTenantDeniedIn(d, account_id);
    if (denied.empty()) denied = currentActorSnapshot().super ? std::string() : accountDeniedIn(d, account_id);
    if (!denied.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, denied); return; }
    std::string plain, out;
    if (!d.db->clientTokenRotate(id, plain, out, err)) { apiNotFound(ctx, err); return; }
    writeAudit(d, role, "client_token.rotate", std::to_string(id));
    refreshTokenCacheIn(d);
    refreshGroupAclIn(d);
    kickClientsIn(d, {}, id, "token rotated");
    json j = json::parse(out, nullptr, false);
    if (j.is_discarded()) j = json::object();
    j["token"] = plain;
    ctx->send(j.dump());
}


static void handleClientTokenDelete(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    long long id = atoll(ctx->param("id").c_str());
    DbTokenSpec spec;
    long long account_id = 0;
    std::string err;
    if (!d.db->clientTokenSpec(id, spec, account_id, nullptr, err)) { apiNotFound(ctx, err); return; }
    std::string denied = accountTenantDeniedIn(d, account_id);
    if (denied.empty()) denied = currentActorSnapshot().super ? std::string() : accountDeniedIn(d, account_id);
    if (!denied.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, denied); return; }
    if (!d.db->clientTokenDelete(id, err)) { apiNotFound(ctx, err); return; }
    writeAudit(d, role, "client_token.delete", std::to_string(id));
    refreshTokenCacheIn(d);
    refreshGroupAclIn(d);
    kickClientsIn(d, {}, id, "token revoked");
    ctx->send("{\"ok\":true}");
}


static void handleClientAccountEffective(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string td = accountTenantDeniedIn(d, id);
    if (!td.empty()) { apiError(ctx, HTTP_STATUS_FORBIDDEN, td); return; }
    std::string aj, err;
    if (!d.db->clientAccountGet(id, aj, err)) { apiNotFound(ctx, err); return; }
    json a = json::parse(aj, nullptr, false);
    std::string user = a.is_discarded() ? "" : a.value("username", "");
    std::string out;
    if (!d.db->permEffectiveClient(user, out, err)) { apiBad(ctx, err); return; }
    ctx->send(out);
}



// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerAccessRoutes() {
    AdminDeps d = deps();
    // 接入账号与 Token
    onRoute(d, "account.read", "GET", "/api/v1/client-accounts", handleClientAccounts);
    onRoute(d, "account.read", "GET", "/api/v1/client-accounts/:id", handleClientAccountGet);
    d.service->Handle("POST", "/api/v1/client-accounts", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.write", role); if (rc) return rc;
        handleClientAccountCreate(d, ctx, role); return 200;
    });
    d.service->Handle("PUT", "/api/v1/client-accounts/:id", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.write", role); if (rc) return rc;
        handleClientAccountUpdate(d, ctx, role); return 200;
    });
    d.service->Handle("DELETE", "/api/v1/client-accounts/:id", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.delete", role); if (rc) return rc;
        handleClientAccountDelete(d, ctx, role); return 200;
    });
    d.service->Handle("POST", "/api/v1/client-accounts/:id/kick", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.write", role); if (rc) return rc;
        handleClientAccountKick(d, ctx, role); return 200;
    });
    onRoute(d, "account.read", "GET", "/api/v1/client-accounts/:id/effective", handleClientAccountEffective);
    onRoute(d, "account.read", "GET", "/api/v1/client-accounts/:id/tokens", handleClientTokens);
    d.service->Handle("POST", "/api/v1/client-accounts/:id/tokens", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.write", role); if (rc) return rc;
        handleClientTokenCreate(d, ctx, role); return 200;
    });
    d.service->Handle("PUT", "/api/v1/client-tokens/:id", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.write", role); if (rc) return rc;
        handleClientTokenUpdate(d, ctx, role); return 200;
    });
    d.service->Handle("POST", "/api/v1/client-tokens/:id/rotate", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.write", role); if (rc) return rc;
        handleClientTokenRotate(d, ctx, role); return 200;
    });
    d.service->Handle("DELETE", "/api/v1/client-tokens/:id", [d](const HttpContextPtr& ctx) {
        std::string role; int rc = checkPerm(d, ctx, "account.write", role); if (rc) return rc;
        handleClientTokenDelete(d, ctx, role); return 200;
    });
}

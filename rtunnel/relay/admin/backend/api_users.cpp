#include <algorithm>
// 账号/会话/设备归属 API（SQLite）
#include "common/logging.hpp"
#include "admin_server.hpp"
#include "admin_util.hpp"
#include "cpputil/json.hpp"

#include <ctime>
#include <mutex>
#include <unordered_map>

using nlohmann::json;

extern thread_local AdminActor tl_actor;


// 登录失败限流：username -> (fails, lock_until)
static std::mutex g_login_mu;
static std::unordered_map<std::string, std::pair<int, time_t>> g_login_fail;
static std::unordered_map<std::string, std::pair<int, time_t>> g_ip_fail;

AdminActor AdminServer::currentActor() const { return tl_actor; }

namespace {
bool roleKnown(const std::string& r) {
    return r == "admin" || r == "manager" || r == "operator" || r == "viewer";
}
// actor 能管理的目标账号（admin 不可被管理）；有 account.write 资源即可管理非超管账号
bool canManage(const AdminActor& a, const DbUser& t) {
    if (t.role == "admin") return false;
    if (a.role == "admin" || a.super) return roleKnown(t.role);
    if (a.perms.count("account.write")) return true;
    if (a.role == "manager") return t.role == "operator" || t.role == "viewer";
    return false;
}
bool canCreateRole(const AdminActor& a, const std::string& r) {
    if (r == "admin") return false;
    if (a.role == "admin" || a.super) return true;
    if (a.perms.count("account.write")) return r == "operator" || r == "viewer";
    if (a.role == "manager") return r == "operator" || r == "viewer";
    return false;
}
} // namespace

// 只按设备列表过滤（全部设备 / 超级权限不限制）
bool AdminServer::scopeRestricted() { return devScopeRestricted(); }

std::vector<std::string> AdminServer::myDevids() { return myDevidsOf(deps()); }

bool AdminServer::ownsDevid(const std::string& devid) { return ownsDevidIn(deps(), devid); }

static void handleSetupStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    json j;
    j["initialized"] = d.db->ok() && d.db->initialized();
    j["db"] = d.db->ok();
    ctx->send(j.dump());
}


static void handleSetup(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (!d.db->ok()) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db not available\"}");
        return;
    }
    if (d.db->initialized()) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"already initialized\"}");
        return;
    }
    json req = json::parse(ctx->body(), nullptr, false);
    std::string token = req.value("token", "");
    std::string user = req.value("username", "");
    std::string pass = req.value("password", "");
    if (d.cfg->token.empty() || token != d.cfg->token) {
        ctx->response->status_code = HTTP_STATUS_UNAUTHORIZED;
        ctx->send("{\"error\":\"bad bootstrap token\"}");
        return;
    }
    std::string err;
    if (!d.db->createUser(user, pass, "admin", err)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"" + err + "\"}");
        return;
    }
    writeAudit(d, "setup", "account.create", "admin " + user);
    ctx->send("{\"ok\":true}");
}


static void handleLogin(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (!d.db->ok()) {
        ctx->response->status_code = HTTP_STATUS_SERVICE_UNAVAILABLE;
        ctx->send("{\"error\":\"db not available\"}");
        return;
    }
    json req = json::parse(ctx->body(), nullptr, false);
    std::string user = req.value("username", "");
    std::string pass = req.value("password", "");
    std::string ip = ctx->request->client_addr.ip;
    {
        std::lock_guard<std::mutex> lk(g_login_mu);
        // 失败表只用于短期锁定：定期清掉过期项，避免被随机用户名撑大
        if (g_login_fail.size() > 4096 || g_ip_fail.size() > 4096) {
            time_t now = time(NULL);
            for (auto i = g_login_fail.begin(); i != g_login_fail.end();) {
                if (i->second.second <= now) i = g_login_fail.erase(i);
                else ++i;
            }
            for (auto i = g_ip_fail.begin(); i != g_ip_fail.end();) {
                if (i->second.second <= now) i = g_ip_fail.erase(i);
                else ++i;
            }
            if (g_login_fail.size() > 8192) g_login_fail.clear();
            if (g_ip_fail.size() > 8192) g_ip_fail.clear();
        }
        auto it = g_login_fail.find(user);
        if (it != g_login_fail.end() && it->second.second > time(NULL)) {
            ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
            ctx->send("{\"error\":\"locked, try later\"}");
            return;
        }
        auto ii = g_ip_fail.find(ip);
        if (ii != g_ip_fail.end() && ii->second.second > time(NULL)) {
            ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
            ctx->send("{\"error\":\"too many attempts, try later\"}");
            return;
        }
    }
    DbUser u;
    std::string hash;
    bool ok = d.db->findUser(user, u, &hash) && u.status == "active" &&
              AdminDb::verifyPassword(pass, hash);
    if (!ok) {
        std::lock_guard<std::mutex> lk(g_login_mu);
        auto& st = g_login_fail[user];
        int lf = d.settings->intOf("auth.lock_fails", 5);
        int lm = d.settings->intOf("auth.lock_minutes", 5);
        if (++st.first >= lf) { st.first = 0; st.second = time(NULL) + lm * 60; }
        if (!ip.empty()) {
            auto& is = g_ip_fail[ip];
            if (++is.first >= lf * 3) { is.first = 0; is.second = time(NULL) + lm * 60; }
        }
        ctx->response->status_code = HTTP_STATUS_UNAUTHORIZED;
        ctx->send("{\"error\":\"bad username or password\"}");
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_login_mu);
        g_login_fail.erase(user);
        if (!ip.empty()) g_ip_fail.erase(ip);
    }
    std::string sid = AdminDb::randomHex(32);
    int hours = d.settings->intOf("auth.session_hours", 12);
    if (sid.empty() || !d.db->createSession(AdminDb::sha256Hex(sid), u.id, AdminDb::nowMs() + (long long)hours * 3600 * 1000)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"session create failed\"}");
        return;
    }
    bool https = adminReqIsHttps(ctx);
    ctx->response->headers["Set-Cookie"] =
        "rt_sid=" + sid + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" +
        std::to_string(hours * 3600) + (https ? "; Secure" : "");
    if (https && ctx->request && ctx->request->scheme == "https") {
        // 本地 TLS 终止：顺便告诉浏览器以后只走 HTTPS
        ctx->response->headers["Strict-Transport-Security"] = "max-age=31536000";
    }
    json j;
    j["username"] = u.username;
    j["role"] = u.role;
    writeAudit(d, u.username, "account.login", u.username);
    ctx->send(j.dump());
}


static void handleLogout(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string sid = adminCookieValue(ctx, "rt_sid");
    if (!sid.empty() && d.db->ok()) d.db->dropSession(AdminDb::sha256Hex(sid));
    ctx->response->headers["Set-Cookie"] = "rt_sid=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0" +
        std::string(adminReqIsHttps(ctx) ? "; Secure" : "");
    ctx->send("{\"ok\":true}");
}


static void handleMe(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string role;
    if (checkPerm(d, ctx, "auth", role)) return;
    json j;
    j["id"] = tl_actor.id;
    j["username"] = tl_actor.username;
    j["role"] = tl_actor.role.empty() ? role : tl_actor.role;
    j["super"] = tl_actor.super;
    j["all_devices"] = tl_actor.all_devices;
    j["global_scope"] = tl_actor.global_scope;
    {
        // 只回传真正生效的资源：全局资源需要「全局权限」，否则前端会显示点不动的入口
        nlohmann::json ps = nlohmann::json::array();
        for (const auto& k : tl_actor.perms) {
            if (!tl_actor.super && permIsGlobal(k) && !tl_actor.global_scope) continue;
            ps.push_back(k);
        }
        j["perms"] = ps;
    }
    {
        std::map<std::string, std::string> p;
        d.db->getUserPrefs(tl_actor.id, p);
        std::string dn = p.count("display_name") ? p["display_name"] : tl_actor.username;
        j["display_name"] = dn.empty() ? tl_actor.username : dn;
        j["avatar_color"] = p.count("avatar_color") ? p["avatar_color"] : "";
    }
    ctx->send(j.dump());
}


static void handleUsers(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string role;
    if (checkPerm(d, ctx, "account.read", role)) return;
    std::vector<DbUser> us;
    d.db->listUsers(us);
    json arr = json::array();
    for (auto& u : us) {
        if (tl_actor.role != "admin" && u.role != "operator" && u.role != "viewer") continue;
        json j;
        j["id"] = u.id;
        j["username"] = u.username;
        j["role"] = u.role;
        j["status"] = u.status;
        j["created_ms"] = u.created_ms;
        {
            std::vector<long long> gids;
            d.db->permGroupsOfUser(u.id, gids);
            j["perm_groups"] = gids;
        }
        arr.push_back(j);
    }
    ctx->send(arr.dump());
}


static void handleUserCreate(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    json req = json::parse(ctx->body(), nullptr, false);
    std::string user = req.value("username", "");
    std::string pass = req.value("password", "");
    std::string role = req.value("role", "viewer");
    if (!canCreateRole(actor, role)) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"cannot create this role\"}");
        return;
    }
    // 建账号 = 把该角色的内置组授予对方：组的授权面必须在自己范围内
    DbPermScope rs;
    if (d.db->permRoleScope(role, rs)) {
        std::string why = grantDeniedIn(d, rs);
        if (!why.empty()) {
            ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
            ctx->send("{\"error\":\"" + why + "\"}");
            return;
        }
    }
    std::string err;
    if (!d.db->createUser(user, pass, role, err)) {
        logf_("[admin] create user '%s' failed: %s", user.c_str(), err.c_str());
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"" + err + "\"}");
        return;
    }
    writeAudit(d, actor.username, "account.create", role + " " + user);
    ctx->send("{\"ok\":true}");
}


static void handleUserPassword(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    json req = json::parse(ctx->body(), nullptr, false);
    std::string oldp = req.value("old_password", "");
    std::string newp = req.value("new_password", "");
    if ((int)newp.size() < d.settings->intOf("auth.password_min", 8)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"password too short\"}");
        return;
    }
    DbUser target;
    if (!d.db->findUserById(id, target)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"no such user\"}");
        return;
    }
    if (actor.id == id) {
        DbUser me;
        std::string hash;
        if (!d.db->findUser(actor.username, me, &hash) || !AdminDb::verifyPassword(oldp, hash)) {
            ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
            ctx->send("{\"error\":\"old password wrong\"}");
            return;
        }
    } else {
        DbPermScope ts;
        d.db->permScopeOfUser(id, ts);
        // 重置他人密码等同于接管账号：目标当前权限必须在自己的范围内
        if (!permAllowed("account.write") || !manageDeniedIn(d, ts).empty()) {
            ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
            ctx->send("{\"error\":\"forbidden\"}");
            return;
        }
    }
    std::string err;
    if (!d.db->setPassword(id, newp, err)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"" + err + "\"}");
        return;
    }
    d.db->dropUserSessions(id);
    d.console_ws->kickUser(id, "password changed");
    writeAudit(d, actor.username, "account.password", target.username);
    ctx->send("{\"ok\":true}");
}


static void handleUserStatus(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    json req = json::parse(ctx->body(), nullptr, false);
    std::string status = req.value("status", "");
    if (status != "active" && status != "disabled") {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad status\"}");
        return;
    }
    DbUser target;
    if (!d.db->findUserById(id, target)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"no such user\"}");
        return;
    }
    DbPermScope ts;
    d.db->permScopeOfUser(id, ts);
    bool allowed = canManage(actor, target) && manageDeniedIn(d, ts).empty();
    if (!allowed || id == actor.id) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    d.db->setStatus(id, status);
    if (status == "disabled") {
        d.db->dropUserSessions(id);
        d.console_ws->kickUser(id, "account disabled");
    }
    writeAudit(d, actor.username, "account.status", target.username + " " + status);
    ctx->send("{\"ok\":true}");
}


static void handleUserDelete(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    DbUser target;
    if (!d.db->findUserById(id, target)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"no such user\"}");
        return;
    }
    DbPermScope ts;
    d.db->permScopeOfUser(id, ts);
    bool allowed = canManage(actor, target) && manageDeniedIn(d, ts).empty();
    if (!allowed || id == actor.id) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"forbidden\"}");
        return;
    }
    d.db->removeUser(id);
    d.console_ws->kickUser(id, "account deleted");
    writeAudit(d, actor.username, "account.delete", target.username);
    ctx->send("{\"ok\":true}");
}


static void handleUserRole(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor) {
    long long id = atoll(ctx->param("id").c_str());
    json req = json::parse(ctx->body(), nullptr, false);
    std::string role = req.value("role", "");
    if (!roleKnown(role)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad role\"}");
        return;
    }
    DbUser target;
    if (!d.db->findUserById(id, target)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"no such user\"}");
        return;
    }
    DbPermScope before;
    d.db->permScopeOfUser(id, before);
    DbPermScope rs;
    bool have_role_scope = d.db->permRoleScope(role, rs);
    std::string why = manageDeniedIn(d, before);
    if (why.empty() && have_role_scope) why = grantDeniedIn(d, rs);
    if (!canManage(actor, target) || id == actor.id || !canCreateRole(actor, role) || !why.empty()) {
        ctx->response->status_code = HTTP_STATUS_FORBIDDEN;
        ctx->send("{\"error\":\"" + (why.empty() ? std::string("forbidden") : why) + "\"}");
        return;
    }
    if (!d.db->setRole(id, role)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db error\"}");
        return;
    }
    writeAudit(d, actor.username, "account.role", target.username + " -> " + role);
    // 角色决定未分组时的回落权限，改完让该账号的 WS 重新握手
    d.console_ws->kickUser(id, "role changed");
    ctx->send("{\"ok\":true}");
}


static void handleDeviceList(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string role;
    if (checkPerm(d, ctx, "device.view", role)) return;
    std::vector<std::string> ds;
    d.db->deviceList(ds);
    json arr = json::array();
    for (auto& dev : ds) {
        if (devScopeRestricted() && !ownsDevidIn(d, dev)) continue;
        json j;
        j["devid"] = dev;
        arr.push_back(j);
    }
    ctx->send(arr.dump());
}




// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerAccountRoutes() {
    AdminDeps d = deps();
    // 当前登录账号（/me 的 handler 在本文件，所以在这里登记；设置模块只登记 settings 与 profile）
    onRoute(d, "auth", "GET", "/api/v1/me", handleMe);
    // 账号/会话（公开接口由 handler 自己校验）
    d.service->Handle("GET", "/api/v1/setup/status", [d](const HttpContextPtr& ctx) {
        handleSetupStatus(d, ctx); return (int)ctx->response->status_code;
    });
    d.service->Handle("POST", "/api/v1/setup", [d](const HttpContextPtr& ctx) {
        handleSetup(d, ctx); return (int)ctx->response->status_code;
    });
    d.service->Handle("POST", "/api/v1/login", [d](const HttpContextPtr& ctx) {
        handleLogin(d, ctx); return (int)ctx->response->status_code;
    });
    d.service->Handle("POST", "/api/v1/logout", [d](const HttpContextPtr& ctx) {
        handleLogout(d, ctx); return (int)ctx->response->status_code;
    });
    d.service->Handle("GET", "/api/v1/users", [d](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(d, ctx, "account.read", role);
        if (rc) return rc;
        handleUsers(d, ctx); return (int)ctx->response->status_code;
    });
    d.service->Handle("POST", "/api/v1/users", [d](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(d, ctx, "account.write", role);
        if (rc) return rc;
        handleUserCreate(d, ctx, currentActorSnapshot());
        return 200;
    });
    d.service->Handle("PUT", "/api/v1/users/:id/password", [d](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(d, ctx, "auth", role);
        if (rc) return rc;
        handleUserPassword(d, ctx, currentActorSnapshot());
        return 200;
    });
    d.service->Handle("PUT", "/api/v1/users/:id/status", [d](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(d, ctx, "account.write", role);
        if (rc) return rc;
        handleUserStatus(d, ctx, currentActorSnapshot());
        return 200;
    });
    d.service->Handle("PUT", "/api/v1/users/:id/role", [d](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(d, ctx, "account.write", role);
        if (rc) return rc;
        handleUserRole(d, ctx, currentActorSnapshot());
        return (int)ctx->response->status_code;
    });
    d.service->Handle("DELETE", "/api/v1/users/:id", [d](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(d, ctx, "account.delete", role);
        if (rc) return rc;
        handleUserDelete(d, ctx, currentActorSnapshot());
        return 200;
    });
    d.service->Handle("GET", "/api/v1/devices", [d](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(d, ctx, "device.view", role);
        if (rc) return rc;
        handleDeviceList(d, ctx); return (int)ctx->response->status_code;
    });
}

// 插件开放平台：开发者主体、成员与发布令牌。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_service.hpp"

#include "cpputil/json.hpp"

#include <cstdlib>
#include <string>

using nlohmann::json;

namespace {

bool anyPerm(const AdminDeps& d) {
    return hasPermIn(d, "plugin.read") || hasPermIn(d, "plugin.publish") ||
           hasPermIn(d, "plugin.developer") || hasPermIn(d, "plugin.review") ||
           hasPermIn(d, "plugin.write") || hasPermIn(d, "plugin.moderate");
}

bool canManageAll(const AdminDeps& d) {
    return hasPermIn(d, "plugin.developer") || hasPermIn(d, "plugin.write");
}

bool isOwner(const AdminDeps& d, long long dev_id, const AdminActor& a, std::string& role) {
    if (canManageAll(d)) return true;
    if (a.id <= 0) return false;
    std::string err;
    d.db->pluginDevMemberRole(dev_id, a.id, role, err);
    return role == "owner";
}

bool isMember(const AdminDeps& d, long long dev_id, const AdminActor& a) {
    if (a.id <= 0) return false;
    std::string role, err;
    d.db->pluginDevMemberRole(dev_id, a.id, role, err);
    return !role.empty();
}

json slicePage(const json& out, int page, int page_size) {
    json j = out.is_object() ? out : json::object();
    json items = j.contains("items") && j["items"].is_array() ? j["items"] : json::array();
    int total = (int)items.size();
    if (j.contains("total") && j["total"].is_number_integer()) total = j["total"].get<int>();
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 20;
    if (page_size > 100) page_size = 100;
    json out_items = json::array();
    int start = (page - 1) * page_size;
    for (int i = start; i < (int)items.size() && i < start + page_size; ++i)
        out_items.push_back(items[i]);
    return json{{"items", out_items}, {"total", total}, {"page", page}, {"page_size", page_size}};
}

void handleDevList(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (!anyPerm(d)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    AdminActor a = currentActorSnapshot();
    long long uid = 0;
    if (!(canManageAll(d) || hasPermIn(d, "plugin.review") || a.super)) uid = a.id;
    std::string out;
    if (!d.db->pluginDevList(ctx->param("q"), uid, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    apiJson(ctx, slicePage(json::parse(out, nullptr, false), page, page_size));
}

void handleDevCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    AdminActor a = currentActorSnapshot();
    std::string devkey = reqStr(req, "devkey");
    std::string name = reqStr(req, "name");
    std::string bio = reqStr(req, "bio");
    std::string contact = reqStr(req, "contact");
    std::string homepage = reqStr(req, "homepage");
    if (name.empty()) name = devkey;
    if (!homepage.empty() && !pluginplatform::validUrl(homepage)) {
        apiBad(ctx, "homepage 只允许 http:// 或 https:// 链接");
        return;
    }
    long long owner = reqInt(req, "owner_user_id", a.id > 0 ? a.id : 0);
    if (owner > 0) {
        DbUser u;
        if (!d.db->findUserById(owner, u)) {
            apiBad(ctx, "owner_user_id 账号不存在");
            return;
        }
    }
    long long id = 0;
    std::string err;
    if (!d.db->pluginDevCreate(devkey, name, bio, contact, homepage, owner, id, err)) {
        apiBad(ctx, err.empty() ? "创建开发者失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.developer.create",
               "devkey=" + devkey + " name=" + name + " id=" + std::to_string(id));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"id", id}, {"devkey", devkey}}}});
}

void handleDevGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    if (!anyPerm(d)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "forbidden");
        return;
    }
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    AdminActor a = currentActorSnapshot();
    std::string out, err;
    if (!d.db->pluginDevGet(id, out, err)) {
        apiNotFound(ctx, err.empty() ? "开发者不存在" : err);
        return;
    }
    json j = json::parse(out, nullptr, false);
    if (!j.is_object()) j = json::object();
    bool priv = canManageAll(d) || hasPermIn(d, "plugin.review") || a.super || isMember(d, id, a);
    if (!priv) {
        j.erase("members");
        j.erase("plugins");
        j.erase("contact");
    }
    apiJson(ctx, j);
}

void handleDevUpdate(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    AdminActor a = currentActorSnapshot();
    std::string role, err;
    bool priv = canManageAll(d) || a.super;
    bool owner = isOwner(d, id, a, role);
    if (!priv && !owner) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权修改该开发者");
        return;
    }
    std::string devkey, cur_name, cur_bio, cur_contact, cur_home, cur_other;
    long long owner_uid = 0;
    int verified = 0, auto_pub = 0;
    if (!d.db->pluginDevInfo(id, devkey, owner_uid, verified, auto_pub, cur_other, cur_name,
                             cur_bio, cur_contact, cur_home, err)) {
        apiNotFound(ctx, err);
        return;
    }
    json req = reqBodyObj(ctx);
    auto pick = [&](const char* k, std::string& dst) {
        if (req.contains(k) && req[k].is_string()) dst = req[k].get<std::string>();
    };
    pick("name", cur_name);
    pick("bio", cur_bio);
    pick("contact", cur_contact);
    pick("homepage", cur_home);
    if (!cur_home.empty() && !pluginplatform::validUrl(cur_home)) {
        apiBad(ctx, "homepage 只允许 http:// 或 https:// 链接");
        return;
    }
    if (priv) {
        if (req.contains("status") && req["status"].is_string()) {
            cur_other = req["status"].get<std::string>();
            if (cur_other != "active" && cur_other != "suspended") {
                apiBad(ctx, "status 只能是 active/suspended");
                return;
            }
        }
        if (req.contains("verified")) verified = reqBool(req, "verified", false) ? 1 : 0;
        if (req.contains("auto_publish")) auto_pub = reqBool(req, "auto_publish", false) ? 1 : 0;
    } else {
        if (req.contains("status") || req.contains("verified") || req.contains("auto_publish")) {
            apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有平台管理员可修改 status/verified/auto_publish");
            return;
        }
    }
    if (cur_name.empty()) {
        apiBad(ctx, "name 不能为空");
        return;
    }
    if (!d.db->pluginDevUpdate(id, cur_name, cur_bio, cur_contact, cur_home, cur_other, verified,
                              auto_pub, err)) {
        apiBad(ctx, err);
        return;
    }
    writeAudit(d, a.username, "plugin.developer.update", "id=" + std::to_string(id));
    apiOk(ctx);
}

void handleDevMemberAdd(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    AdminActor a = currentActorSnapshot();
    std::string role;
    if (!isOwner(d, id, a, role)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有开发者 owner 或平台管理员可管理成员");
        return;
    }
    json req = reqBodyObj(ctx);
    long long uid = reqInt(req, "user_id", 0);
    std::string mrole = reqStr(req, "role", "member");
    if (uid <= 0) {
        apiBad(ctx, "user_id 不合法");
        return;
    }
    DbUser u;
    if (!d.db->findUserById(uid, u)) {
        apiNotFound(ctx, "账号不存在");
        return;
    }
    std::string err;
    if (!d.db->pluginDevAddMember(id, uid, mrole, err)) {
        apiBad(ctx, err);
        return;
    }
    writeAudit(d, a.username, "plugin.developer.member.add",
               "dev=" + std::to_string(id) + " user=" + std::to_string(uid) + " role=" + mrole);
    apiJson(ctx, json{{"ok", true}, {"data", json{{"user_id", uid}, {"username", u.username},
                                                  {"role", mrole}}}});
}

void handleDevMemberRemove(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    long long uid = atoll(ctx->param("user_id").c_str());
    if (id <= 0 || uid <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    AdminActor a = currentActorSnapshot();
    std::string role;
    if (!isOwner(d, id, a, role)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有开发者 owner 或平台管理员可管理成员");
        return;
    }
    std::string tr, err;
    d.db->pluginDevMemberRole(id, uid, tr, err);
    if (tr == "owner") {
        int n = 0;
        if (d.db->pluginDevOwnerCount(id, n, err) && n <= 1) {
            apiBad(ctx, "至少保留一个 owner");
            return;
        }
    }
    if (!d.db->pluginDevRemoveMember(id, uid, err)) {
        apiBad(ctx, err);
        return;
    }
    writeAudit(d, a.username, "plugin.developer.member.remove",
               "dev=" + std::to_string(id) + " user=" + std::to_string(uid));
    apiOk(ctx);
}

void handleDevTokenCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    AdminActor a = currentActorSnapshot();
    if (a.token_id > 0) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "API Token 不能创建发布令牌");
        return;
    }
    std::string role, err;
    bool owner = isOwner(d, id, a, role);
    if (!owner) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "只有开发者 owner 或平台管理员可创建发布令牌");
        return;
    }
    json req = reqBodyObj(ctx);
    long long uid = reqInt(req, "user_id", a.id);
    if (uid <= 0) {
        std::string devkey, n, b, c, h;
        long long ou = 0;
        int v = 0, ap = 0;
        if (d.db->pluginDevInfo(id, devkey, ou, v, ap, role, n, b, c, h, err)) uid = ou;
    }
    if (uid <= 0) {
        apiBad(ctx, "缺少 user_id");
        return;
    }
    if (uid != a.id) {
        std::string r2;
        d.db->pluginDevMemberRole(id, uid, r2, err);
        if (r2.empty()) {
            apiBad(ctx, "该账号不是此开发者的成员");
            return;
        }
    }
    std::string name = reqStr(req, "name", "plugin-publish");
    long long expires = reqInt(req, "expires_at_ms", 0);
    if (expires <= 0 && reqInt(req, "expires_in_days", 0) > 0)
        expires = AdminDb::nowMs() + reqInt(req, "expires_in_days", 0) * 86400000LL;
    std::string plain, out;
    if (!d.db->pluginDevTokenCreate(id, uid, name, expires, a.username, plain, out, err)) {
        apiBad(ctx, err.empty() ? "创建发布令牌失败" : err);
        return;
    }
    json j = json::parse(out, nullptr, false);
    if (!j.is_object()) j = json::object();
    writeAudit(d, a.username, "plugin.developer.token.create",
               "dev=" + std::to_string(id) + " user=" + std::to_string(uid) +
                   " prefix=" + j.value("token_prefix", std::string()));
    j["token"] = plain;
    apiJson(ctx, j);
}

} // namespace

void AdminServer::registerPluginDeveloperRoutes() {
    AdminDeps d = deps();
    onRoute(d, "auth", "GET", "/api/v1/plugin-developers", ::handleDevList);
    onRoute(d, "plugin.developer|plugin.write", "POST", "/api/v1/plugin-developers",
            ::handleDevCreate);
    onRoute(d, "auth", "GET", "/api/v1/plugin-developers/:id", ::handleDevGet);
    onRoute(d, "auth", "PATCH", "/api/v1/plugin-developers/:id", ::handleDevUpdate);
    onRoute(d, "auth", "POST", "/api/v1/plugin-developers/:id/members",
            ::handleDevMemberAdd);
    onRoute(d, "auth", "DELETE", "/api/v1/plugin-developers/:id/members/:user_id",
            ::handleDevMemberRemove);
    onRoute(d, "auth", "POST", "/api/v1/plugin-developers/:id/tokens",
            ::handleDevTokenCreate);
}

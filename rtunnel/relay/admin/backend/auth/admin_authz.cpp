#include "core/admin_types.hpp"

#include "common/logging.hpp"

// 请求级身份：由 admin_server.cpp 定义，HTTP worker 线程内读同一份
extern thread_local AdminActor tl_actor;

// 授权边界与「撤权联动」。
//
// 这些判断只依赖 tl_actor（当前请求身份）+ AdminDb + 数据面回调，与 AdminServer
// 的其它状态无关，所以拆成自由函数：权限类模块迁出 AdminServer 时直接调用，
// AdminServer 上的同名成员只做一行转调（尚未迁移的模块照旧可用）。

std::string grantDeniedIn(const AdminDeps& d, const DbPermScope& want) {
    (void)d;
    if (tl_actor.super) return std::string();
    if (want.super) return "只有超级管理员可以操作超级权限组";
    for (const auto& r : want.resources) {
        if (!tl_actor.perms.count(r)) return "不能授予自己没有的资源: " + r;
        // 全局键会影响范围外设备/整机配置，需要自己拥有「全局权限」
        if (permIsGlobal(r) && !tl_actor.global_scope)
            return "不能授予全局资源（需要全局权限）: " + r;
    }
    if (want.global_scope && !tl_actor.global_scope) return "不能授予全局权限";
    if (want.all_devices && !tl_actor.all_devices) return "不能授予全部设备";
    if (!tl_actor.all_devices) {
        for (const auto& dev : want.devices) {
            if (!tl_actor.devices.count(dev)) return "不能授予自己无权访问的设备: " + dev;
        }
    }
    if (!adminPortsCovered(tl_actor.ports, want.ports)) return "不能授予超出自己范围的端口: " + want.ports;
    return std::string();
}

std::string manageDeniedIn(const AdminDeps& d, const DbPermScope& target) {
    (void)d;
    if (tl_actor.super) return std::string();
    if (target.super) return "只有超级管理员可以操作超级权限组";
    for (const auto& r : target.resources) {
        if (!tl_actor.perms.count(r)) return "目标当前权限高于你的权限，不能修改: " + r;
        if (permIsGlobal(r) && !tl_actor.global_scope)
            return "目标拥有全局权限，不能修改: " + r;
    }
    if (target.global_scope && !tl_actor.global_scope) return "目标拥有全局权限，不能修改";
    if (target.all_devices && !tl_actor.all_devices) return "目标拥有全部设备权限，不能修改";
    if (!tl_actor.all_devices) {
        for (const auto& dev : target.devices) {
            if (!tl_actor.devices.count(dev))
                return "目标当前设备超出你的范围，不能修改: " + dev;
        }
    }
    if (!adminPortsCovered(tl_actor.ports, target.ports))
        return "目标当前端口范围超出你的范围，不能修改: " + target.ports;
    return std::string();
}

bool subjectScopeIn(const AdminDeps& d, const std::string& type, const std::string& id,
                    DbPermScope& out) {
    if (d.db == nullptr) return false;
    if (type == "user") {
        DbUser u;
        if (!d.db->findUserById(atoll(id.c_str()), u)) return false;
        return d.db->permScopeOfUser(u.id, out);
    }
    if (type == "client") return d.db->permScopeOfClient(atoll(id.c_str()), out);
    if (type == "atk") {
        DbTokenSpec spec;
        long long uid = 0;
        std::string uname, terr;
        if (!d.db->adminTokenSpec(atoll(id.c_str()), spec, uid, uname, nullptr, terr)) return false;
        DbUser u;
        if (!d.db->findUserById(uid, u)) return false;
        return d.db->permScopeOfAdminToken(atoll(id.c_str()), uid, out);
    }
    if (type == "rtk") {
        DbTokenSpec spec;
        long long aid = 0;
        std::string terr;
        if (!d.db->clientTokenSpec(atoll(id.c_str()), spec, aid, nullptr, terr)) return false;
        return d.db->permScopeOfClientToken(atoll(id.c_str()), aid, out);
    }
    return false;
}

std::string accountDeniedIn(const AdminDeps& d, long long account_id) {
    DbPermScope sc;
    if (d.db == nullptr || !d.db->permScopeOfClient(account_id, sc)) return "接入账号不存在";
    return manageDeniedIn(d, sc);
}

std::string accountTenantDeniedIn(const AdminDeps& d, long long account_id) {
    if (!tl_actor.is_client) return std::string();   // 控制台账号可以跨租户运维
    long long t = 0;
    if (d.db == nullptr || !d.db->tenantOfClient(account_id, t)) return "接入账号不存在";
    if (t != tl_actor.tenant_id) return "不在本租户";
    return std::string();
}

std::string subjectTenantDeniedIn(const AdminDeps& d, const std::string& type,
                                  const std::string& id) {
    if (!tl_actor.is_client) return std::string();
    if (type == "client") return accountTenantDeniedIn(d, atoll(id.c_str()));
    if (type == "rtk") {
        DbTokenSpec spec;
        long long acc = 0;
        std::string err;
        if (d.db == nullptr || !d.db->clientTokenSpec(atoll(id.c_str()), spec, acc, nullptr, err))
            return "令牌不存在";
        return accountTenantDeniedIn(d, acc);
    }
    return "接入令牌不能操作该对象";
}

std::string grantGroupsDeniedIn(const AdminDeps& d, const std::vector<long long>& ids) {
    for (long long id : ids) {
        DbPermScope gs;
        if (d.db == nullptr || !d.db->permGroupScope(id, gs)) return "权限组不存在: " + std::to_string(id);
        std::string why = grantDeniedIn(d, gs);
        if (!why.empty()) return why;
    }
    return std::string();
}

std::map<long long, DbPermScope> snapshotUserScopesIn(const AdminDeps& d) {
    std::map<long long, DbPermScope> out;
    std::vector<DbUser> us;
    if (d.db == nullptr || !d.db->ok() || !d.db->listUsers(us)) return out;
    for (auto& u : us) {
        DbPermScope sc;
        d.db->permScopeOfUser(u.id, sc);
        out[u.id] = std::move(sc);
    }
    return out;
}

int kickClientsIn(const AdminDeps& d, const std::vector<std::string>& users, long long token_id,
                  const char* reason) {
    if (users.empty() && token_id <= 0) return 0;
    if (d.relay == nullptr) return 0;
    std::string why = reason ? reason : "revoked";
    std::string out = callRelayVia(d, [d, users, token_id, why]() {
        return std::to_string(d.relay->kickClientSessions(users, token_id, why.c_str()));
    });
    int n = atoi(out.c_str());
    if (n > 0) logf_("[admin] %s: closed %d client session(s)", why.c_str(), n);
    return n;
}

void kickClientsByIdIn(const AdminDeps& d, long long account_id, const char* reason) {
    std::string aj, err;
    if (d.db == nullptr || !d.db->clientAccountGet(account_id, aj, err)) return;
    auto a = nlohmann::json::parse(aj, nullptr, false);
    if (a.is_discarded()) return;
    std::string user = a.value("username", std::string());
    if (!user.empty()) kickClientsIn(d, {user}, -1, reason);
}

void kickSubjectShrunkIn(const AdminDeps& d, const std::string& type, const std::string& id,
                         const DbPermScope& before, const char* reason) {
    DbPermScope after;
    if (!subjectScopeIn(d, type, id, after)) return;
    if (dbPermCovers(after, before)) return;   // 扩容/改名不打断
    if (type == "client") {
        kickClientsByIdIn(d, atoll(id.c_str()), reason);
    }
    else if (type == "rtk") {
        kickClientsIn(d, {}, atoll(id.c_str()), reason);
    }
    else if (type == "atk") {
        if (d.console_ws) d.console_ws->kickToken(atoll(id.c_str()), reason);
    }
}

void kickConsoleWsShrunkIn(const AdminDeps& d, const std::map<long long, DbPermScope>& before,
                           const char* reason) {
    if (before.empty() || d.db == nullptr || d.console_ws == nullptr) return;
    int n = 0;
    for (auto& kv : before) {
        DbUser u;
        if (!d.db->findUserById(kv.first, u) || u.status != "active") {
            n += d.console_ws->kickUser(kv.first, reason);
            continue;
        }
        DbPermScope after;
        d.db->permScopeOfUser(u.id, after);
        // 新范围覆盖旧范围 = 没缩；否则断开
        if (!dbPermCovers(after, kv.second)) n += d.console_ws->kickUser(kv.first, reason);
    }
    if (n > 0) logf_("[admin] console ws: %d session(s) closed (%s)", n, reason ? reason : "revoked");
}

void kickDevicesOfDtkIn(const AdminDeps& d, long long dtk_id) {
    std::vector<std::string> devids;
    if (d.db == nullptr || !d.db->deviceDevidsForDtk(dtk_id, devids) || devids.empty()) return;
    if (d.relay != nullptr) {
        callRelayVia(d, [d, &devids]() {
            for (const auto& dev : devids) d.relay->kickAgent(dev.c_str());
            return std::string("1");
        });
    }
    for (const auto& dev : devids) {
        writeAuditEx(d, "device.kick", "agent", dev, "ok", "device token revoked/rotated");
    }
}

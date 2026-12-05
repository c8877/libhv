// 分组 ACL 刷新 API
#include "core/admin_server.hpp"
#include "cpputil/json.hpp"

using nlohmann::json;

void refreshGroupAclIn(const AdminDeps& d) {
    AdminDb* db = d.db;
    if (db == nullptr) return;
    if (!db->ok()) return;
    std::vector<DbGroupAclRule> rules;
    std::set<std::string> users;
    std::set<long long> scoped_tokens;
    if (!db->permClientRules(rules, users, scoped_tokens)) return;
    std::map<std::string, long long> device_tenants;
    db->deviceTenants(device_tenants);
    std::vector<GroupAclRule> out;
    for (auto& r : rules) {
        GroupAclRule g;
        g.user = r.user;
        g.devid = r.devid;
        g.view = r.view;
        g.ports = r.ports;
        g.tty = r.tty;
        g.tty_write = r.tty_write;
        g.shell = r.shell;
        g.file = r.file;
        g.svc = r.svc;
        g.token_id = r.token_id;
        g.tenant_id = r.tenant_id;
        out.push_back(g);
        users.insert(r.user);
    }
    callRelayVia(d, [d, out, users, scoped_tokens, device_tenants]() {
        d.relay->setGroupAcl(out, users, scoped_tokens, device_tenants);
        return std::string();
    });
}

void refreshTokenCacheIn(const AdminDeps& d) {
    if (d.db == nullptr || !d.db->ok()) return;
    std::string policies;
    if (!d.db->clientAuthPolicies(policies)) return;
    callRelayVia(d, [d, policies]() {
        d.relay->setAuthPolicies(policies);
        return std::string();
    });
}

// ---- 成员版本（其余模块还在用）----
void AdminServer::refreshGroupAcl() { refreshGroupAclIn(deps()); }
void AdminServer::refreshTokenCache() { refreshTokenCacheIn(deps()); }

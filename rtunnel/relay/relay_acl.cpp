#include "relay_acl.hpp"

#include "common/logging.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

// 一条规则是否真的授予了什么。permClientRules 对「显式绑定空组」的令牌会下发
// devid="*" 的全空规则用于拒绝；它和「只给 device.view」的规则形状不同，靠 view 位区分。
bool ruleGrants(const GroupAclRule& r) {
    return r.view || r.shell || r.file > 0 || r.svc || r.tty_write || !r.ports.empty() || !r.tty.empty();
}

// "*" 只支持后缀通配（devid/串口路径用），大小写敏感
int pattern_match(const char* pat, const char* s) {
    size_t n = strlen(pat);
    if (n > 0 && pat[n - 1] == '*') return strncmp(pat, s, n - 1) == 0;
    return strcmp(pat, s) == 0;
}

// "22,8080,9000-9100,*"
bool portAllowed(const std::string& ports, uint16_t port) {
    if (ports.empty()) return false;
    size_t pos = 0;
    while (pos <= ports.size()) {
        size_t comma = ports.find(',', pos);
        std::string one = ports.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        while (!one.empty() && (one[0] == ' ' || one[0] == '\t')) one.erase(0, 1);
        if (one == "*") return true;
        size_t dash = one.find('-');
        if (dash == std::string::npos) {
            if (atoi(one.c_str()) == port) return true;
        } else {
            int lo = atoi(one.substr(0, dash).c_str());
            int hi = atoi(one.substr(dash + 1).c_str());
            if (lo <= port && port <= hi) return true;
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

// "/dev/ttyS0,/dev/ttyUSB*"
bool ttyAllowed(const std::string& ttys, const char* path) {
    if (ttys.empty() || !path || !path[0]) return false;
    size_t pos = 0;
    while (pos <= ttys.size()) {
        size_t comma = ttys.find(',', pos);
        std::string one = ttys.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        while (!one.empty() && (one[0] == ' ' || one[0] == '\t')) one.erase(0, 1);
        if (!one.empty() && pattern_match(one.c_str(), path)) return true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

} // namespace

void GroupAcl::set(std::vector<GroupAclRule> rules, std::set<std::string> users,
                   std::set<long long> scoped_tokens,
                   std::map<std::string, long long> device_tenants) {
    rules_ = std::move(rules);
    grouped_users_ = std::move(users);
    scoped_tokens_ = std::move(scoped_tokens);
    device_tenant_ = std::move(device_tenants);
    logf_d_("[relay] group acl: %zu rules, %zu grouped users, %zu scoped tokens", rules_.size(),
            grouped_users_.size(), scoped_tokens_.size());
}

bool GroupAcl::applies(const GroupAclRule& r, const char* user, long long token_id) const {
    if (r.user != user) return false;
    if (token_id != 0 && scoped_tokens_.count(token_id)) return r.token_id == token_id;
    return r.token_id == 0;
}

long long GroupAcl::tenantOf(const char* devid) const {
    if (devid == nullptr) return 1;
    auto it = device_tenant_.find(devid);
    return it == device_tenant_.end() ? 1 : it->second;
}

bool GroupAcl::device(const char* user, long long token_id, const char* devid) const {
    if (user == nullptr || devid == nullptr) return false;
    long long dev_tenant = tenantOf(devid);
    for (auto& r : rules_) {
        if (!applies(r, user, token_id)) continue;
        if (!ruleGrants(r)) continue;
        if (r.tenant_id != dev_tenant) continue;
        if (pattern_match(r.devid.c_str(), devid)) return true;
    }
    return false;
}

GroupAclGrant GroupAcl::grantOf(const char* user, long long token_id, const char* devid) const {
    GroupAclGrant g;
    if (user == nullptr || devid == nullptr) return g;
    long long dev_tenant = tenantOf(devid);
    auto add = [](std::string& dst, const std::string& src) {
        if (src.empty()) return;
        if (dst.empty()) {
            dst = src;
            return;
        }
        // 去重的逗号拼接；规则数不多，线性查一下即可
        size_t pos = 0;
        while (pos <= dst.size()) {
            size_t comma = dst.find(',', pos);
            std::string one = dst.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (one == src) return;
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        dst += ",";
        dst += src;
    };
    for (auto& r : rules_) {
        if (!applies(r, user, token_id)) continue;
        if (!ruleGrants(r)) continue;
        if (r.tenant_id != dev_tenant) continue;
        if (!pattern_match(r.devid.c_str(), devid)) continue;
        g.device = true;
        if (r.view) g.view = true;
        add(g.ports, r.ports);
        add(g.tty, r.tty);
        if (r.tty_write) g.tty_write = true;
        if (r.shell) g.shell = true;
        if (r.file > g.file) g.file = r.file;
        if (r.svc) g.svc = true;
    }
    return g;
}

std::vector<const GroupAclRule*> GroupAcl::rulesFor(const char* user, long long token_id) const {
    std::vector<const GroupAclRule*> out;
    if (user == nullptr) return out;
    for (auto& r : rules_) {
        if (applies(r, user, token_id) && ruleGrants(r)) out.push_back(&r);
    }
    return out;
}

bool GroupAcl::check(const char* user, long long token_id, const char* devid, uint16_t port, int is_shell,
                     const char* tty_path, int tty_write, int is_fs, int fs_rw, int is_svc) const {
    if (user == nullptr || devid == nullptr) return false;
    long long dev_tenant = tenantOf(devid);
    for (auto& r : rules_) {
        if (!applies(r, user, token_id)) continue;
        if (r.tenant_id != dev_tenant) continue;   // 跨租户一律不匹配
        if (!pattern_match(r.devid.c_str(), devid)) continue;
        if (is_shell) {
            if (r.shell) return true;
        } else if (tty_path && tty_path[0]) {
            // 只读监听只需 tty.read；普通打开 / 强制接管要求 tty.write
            if (ttyAllowed(r.tty, tty_path) && (tty_write == 0 || r.tty_write)) return true;
        } else if (is_fs) {
            if (r.file >= (fs_rw ? 2 : 1)) return true;
        } else if (is_svc) {
            if (r.svc) return true;
        } else if (portAllowed(r.ports, port)) {
            return true;
        }
    }
    return false;
}

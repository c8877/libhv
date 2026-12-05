// 端口/TTY 上限求交、能力交集，以及接入账号的数据面规则。
#include "auth/perm_internal.hpp"

#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

using nlohmann::json;

std::vector<std::string> splitCsv(const std::string& s) {
    std::vector<std::string> out;
    for (auto& one : hv::split(s, ',')) {
        one = hv::trim(one);
        if (!one.empty()) out.push_back(one);
    }
    return out;
}

bool parsePort(const std::string& t, PortRange& r) {
    if (t == "*") { r.lo = 1; r.hi = 65535; return true; }
    size_t d = t.find('-');
    int lo, hi;
    if (d == std::string::npos) {
        lo = hi = atoi(t.c_str());
    } else {
        lo = atoi(t.substr(0, d).c_str());
        hi = atoi(t.substr(d + 1).c_str());
    }
    if (lo < 1 || hi > 65535 || lo > hi) return false;
    r.lo = lo; r.hi = hi;
    return true;
}

std::vector<PortRange> parsePorts(const std::string& s) {
    std::vector<PortRange> out;
    for (auto& t : splitCsv(s)) {
        PortRange r;
        if (parsePort(t, r)) out.push_back(r);
    }
    return out;
}

std::vector<PortRange> intersectRanges(const std::vector<PortRange>& a, const std::vector<PortRange>& b) {
    std::vector<PortRange> out;
    for (auto& x : a) for (auto& y : b) {
        PortRange r;
        r.lo = std::max(x.lo, y.lo);
        r.hi = std::min(x.hi, y.hi);
        if (r.lo <= r.hi) out.push_back(r);
    }
    return out;
}

void subtractRange(std::vector<PortRange>& v, PortRange d) {
    std::vector<PortRange> out;
    for (auto& r : v) {
        if (d.hi < r.lo || d.lo > r.hi) { out.push_back(r); continue; }
        if (r.lo < d.lo) { PortRange x; x.lo = r.lo; x.hi = d.lo - 1; out.push_back(x); }
        if (r.hi > d.hi) { PortRange x; x.lo = d.hi + 1; x.hi = r.hi; out.push_back(x); }
    }
    v.swap(out);
}

std::string joinRanges(std::vector<PortRange> v) {
    if (v.empty()) return "";
    std::sort(v.begin(), v.end(), [](const PortRange& a, const PortRange& b) { return a.lo < b.lo; });
    std::vector<PortRange> merged;
    for (auto& r : v) {
        if (!merged.empty() && r.lo <= merged.back().hi + 1) merged.back().hi = std::max(merged.back().hi, r.hi);
        else merged.push_back(r);
    }
    if (merged.size() == 1 && merged[0].lo == 1 && merged[0].hi == 65535) return "*";
    std::string out;
    char buf[32];
    for (auto& r : merged) {
        if (!out.empty()) out += ",";
        if (r.lo == r.hi) snprintf(buf, sizeof(buf), "%d", r.lo);
        else snprintf(buf, sizeof(buf), "%d-%d", r.lo, r.hi);
        out += buf;
    }
    return out;
}

std::string trimWs(const std::string& s) {
    return hv::trim(s);
}

bool wildcard(const std::string& p) { return !p.empty() && p[p.size() - 1] == '*'; }
std::string wildcardPrefix(const std::string& p) { return p.substr(0, p.size() - 1); }

// cap 是否覆盖 acl 模式
bool ttyCovers(const std::string& cap, const std::string& acl) {
    if (cap == "*" || cap == acl) return true;
    if (wildcard(cap)) {
        std::string cp = wildcardPrefix(cap);
        if (wildcard(acl)) {
            std::string ap = wildcardPrefix(acl);
            return ap.compare(0, cp.size(), cp) == 0 || cp.compare(0, ap.size(), ap) == 0;
        }
        return acl.compare(0, cp.size(), cp) == 0;
    }
    if (wildcard(acl)) {
        std::string ap = wildcardPrefix(acl);
        return cap.compare(0, ap.size(), ap) == 0;
    }
    return false;
}

// 取交集中更窄的一项（前缀更长者更窄；字面量比通配窄）
std::string ttyNarrow(const std::string& cap, const std::string& acl) {
    if (cap == "*" || cap == acl) return acl;
    if (wildcard(cap)) {
        if (!wildcard(acl)) return acl;
        return wildcardPrefix(acl).size() >= wildcardPrefix(cap).size() ? acl : cap;
    }
    return cap;
}

std::string intersectTty(const std::string& acl, const std::string& cap, const std::set<std::string>& disabled) {
    std::vector<std::string> out;
    for (auto& a : splitCsv(acl)) {
        if (disabled.count(a)) continue;
        std::string keep;
        for (auto& c : splitCsv(cap)) {
            if (!ttyCovers(c, a)) continue;
            std::string n = ttyNarrow(c, a);
            if (keep.empty() || n.size() > keep.size()) keep = n;
        }
        if (keep.empty() || disabled.count(keep)) continue;
        if (std::find(out.begin(), out.end(), keep) == out.end()) out.push_back(keep);
    }
    std::string joined;
    for (auto& x : out) { if (!joined.empty()) joined += ","; joined += x; }
    return joined;
}

std::string intersectPorts(const std::string& acl, const std::string& cap, const std::vector<PortRange>& disabled) {
    std::vector<PortRange> r = intersectRanges(parsePorts(acl), parsePorts(cap));
    for (auto& d : disabled) subtractRange(r, d);
    return joinRanges(r);
}

std::vector<PortRange> disabledPortRanges(sqlite3* db) {
    std::vector<PortRange> out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT port_start,port_end FROM port_dict WHERE enabled=0", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            PortRange r;
            r.lo = sqlite3_column_int(st, 0);
            r.hi = sqlite3_column_int(st, 1);
            out.push_back(r);
        }
    }
    sqlite3_finalize(st);
    return out;
}

// 令牌是否曾显式绑定过权限组：显式但组为空 = 无权限，不再回落归属账号
bool tokenGroupsExplicitLocked(sqlite3* db, const char* table, long long id) {
    std::string sql = std::string("SELECT groups_explicit FROM ") + table + " WHERE id=?";
    sqlite3_stmt* st = nullptr;
    bool on = false;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) on = sqlite3_column_int(st, 0) != 0;
        sqlite3_finalize(st);
    }
    return on;
}

// 组内已有令牌记为「显式分配过」：被移出组或删组后保持零权限，不回落归属账号。
// 账号没有回落路径，移出组即零权限，不需要额外标记。
void markGroupMembersExplicit(sqlite3* db, long long group_id) {
    const char* sqls[] = {
        "UPDATE admin_tokens SET groups_explicit=1 WHERE id IN (SELECT CAST(subject_id AS INTEGER)"
        " FROM perm_group_members WHERE group_id=? AND subject_type='atk')",
        "UPDATE client_tokens SET groups_explicit=1 WHERE id IN (SELECT CAST(subject_id AS INTEGER)"
        " FROM perm_group_members WHERE group_id=? AND subject_type='rtk')",
    };
    for (const char* sql : sqls) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, group_id);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
    }
}

// 与设备范围无关的资源：只有拿到全部设备（或 super）才生效，避免受限组
// 通过 relay/dict/权限组等全局键影响范围外的设备或整机配置。
bool permIsGlobalKey(const std::string& key) {
    static const char* kGlobal[] = {
        "relay.read", "relay.write",
        "dict.read", "dict.write",
        "group.read", "group.write", "group.member",
        "account.read", "account.write", "account.delete",
        "token.read", "token.write",
        "cert.read", "cert.write",
        "audit.read", "usage.read",
        "tenant.read", "tenant.write",
        "billing.read", "billing.write",
        "settings.read", "settings.write", "system.shutdown",
        "repo.read", "repo.write", "repo.delete",
        "op.approve",
        "playbook.read", "playbook.write",
        "ai.chat",
    };
    for (const char* k : kGlobal)
        if (key == k) return true;
    return false;
}

std::set<std::string> disabledTtyPatterns(sqlite3* db) {
    std::set<std::string> out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT pattern FROM tty_dict WHERE enabled=0", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) out.insert((const char*)sqlite3_column_text(st, 0));
    }
    sqlite3_finalize(st);
    return out;
}

// 资源键 -> 数据面能力的唯一映射。数据面规则与「有效权限」预览都走这里，
// 避免两处各写一套导致 device.view 隐含 svc、串口只读可写之类的不一致。
struct ClientCaps {
    bool view = false;
    std::string ports;
    std::string tty;
    bool tty_write = false;
    bool shell = false;
    int  file = 0;
    bool svc = false;
};

ClientCaps capsForScope(const DbPermScope& sc, const std::string& portsIn,
                        const std::vector<PortRange>& disabledPorts,
                        const std::set<std::string>& disabledTtys) {
    auto has = [&](const char* k) { return sc.super || sc.resources.count(k) > 0; };
    ClientCaps c;
    c.view = has("device.view");
    if (has("device.port")) c.ports = intersectPorts(portsIn, "*", disabledPorts);
    if (has("device.tty.read") || has("device.tty.write")) c.tty = intersectTty("*", "*", disabledTtys);
    c.tty_write = has("device.tty.write");
    c.shell = has("device.terminal");
    c.file = has("file.write") ? 2 : has("file.read") ? 1 : 0;
    c.svc = has("device.svc");
    return c;
}

// 数据面规则：接入账号 -> 账号级规则（token_id=0），配了权限组的 rtk 令牌再生成令牌级规则。
// 令牌级规则 = 账号授权 ∩ 令牌组；有组但结果为空时靠 scoped_tokens 拒绝，而不是回落到账号规则。
bool AdminDb::permClientRules(std::vector<DbGroupAclRule>& out, std::set<std::string>& users,
                              std::set<long long>& scoped_tokens) {
    std::lock_guard<std::mutex> lk(mu_);
    out.clear();
    users.clear();
    scoped_tokens.clear();
    std::vector<PortRange> disabledPorts = disabledPortRanges(db_);
    std::set<std::string> disabledTtys = disabledTtyPatterns(db_);

    struct AccRow { long long id; std::string user; long long tenant; };
    std::vector<AccRow> accounts;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id,username,tenant_id FROM client_accounts WHERE status='active'"
                               " ORDER BY id", -1, &st, nullptr) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW)
            accounts.push_back({sqlite3_column_int64(st, 0), dbColText(st, 1),
                                sqlite3_column_int64(st, 2)});
    }
    sqlite3_finalize(st);

    for (const auto& acc : accounts) {
        // 所有接入账号都纳入分组鉴权：未分组 = 无权限，不再回落到 --acl
        users.insert(acc.user);

        auto emitFor = [&](const DbPermScope& sc, const std::string& portsIn, long long token_id) {
            if (!sc.has_groups) return;
            ClientCaps caps = capsForScope(sc, portsIn, disabledPorts, disabledTtys);
            DbGroupAclRule base;
            base.user = acc.user;
            base.token_id = token_id;
            base.tenant_id = acc.tenant;
            base.view = caps.view;
            base.ports = caps.ports;
            base.tty = caps.tty;
            base.tty_write = caps.tty_write;
            base.shell = caps.shell;
            base.file = caps.file;
            base.svc = caps.svc;
            auto emit = [&](const std::string& devid) {
                DbGroupAclRule r = base;
                r.devid = devid;
                out.push_back(r);
            };
            if (sc.super || sc.all_devices) emit("*");
            else for (const auto& d : sc.devices) emit(d);
        };

        DbPermScope accScope;
        scopeFromGroupsLocked(db_, "client", std::to_string(acc.id), accScope);
        std::string accPorts = subjectPortsLocked(db_, "client", std::to_string(acc.id));
        emitFor(accScope, accPorts, 0);

        // 该账号下未过期的 rtk 令牌：有令牌组的生成收窄规则
        std::vector<long long> token_ids;
        st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT id FROM client_tokens WHERE account_id=? AND status='active' AND revoked_ms=0"
                " AND (expires_at_ms=0 OR expires_at_ms>?) ORDER BY id",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, acc.id);
            sqlite3_bind_int64(st, 2, nowMs());
            while (sqlite3_step(st) == SQLITE_ROW) token_ids.push_back(sqlite3_column_int64(st, 0));
        }
        sqlite3_finalize(st);

        for (long long tid : token_ids) {
            DbPermScope tokScope;
            scopeFromGroupsLocked(db_, "rtk", std::to_string(tid), tokScope);
            bool explicit_groups = tokenGroupsExplicitLocked(db_, "client_tokens", tid);
            if (!tokScope.has_groups && !explicit_groups) continue;
            scoped_tokens.insert(tid);
            if (!tokScope.has_groups) {
                // 显式绑定过组但当前为空：下发一条全空规则，明确拒绝该令牌
                DbGroupAclRule deny;
                deny.user = acc.user;
                deny.tenant_id = acc.tenant;
                deny.token_id = tid;
                deny.devid = "*";
                out.push_back(deny);
                continue;
            }
            DbPermScope eff = scopeIntersect(accScope, tokScope);
            std::string tokPorts =
                intersectPorts(accPorts, subjectPortsLocked(db_, "rtk", std::to_string(tid)), disabledPorts);
            emitFor(eff, tokPorts, tid);
        }
    }
    return true;
}

// 接入账号的当前生效权限（账号级，不含 rtk 令牌收窄）。
bool AdminDb::permEffectiveClient(const std::string& user, std::string& json_out, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    long long account_id = 0;
    std::string status;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id,status FROM client_accounts WHERE username=?", -1, &st, nullptr) !=
        SQLITE_OK) {
        err = "db error";
        return false;
    }
    sqlite3_bind_text(st, 1, user.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) {
        account_id = sqlite3_column_int64(st, 0);
        status = dbColText(st, 1);
    }
    sqlite3_finalize(st);
    if (!account_id) {
        err = "account not found";
        return false;
    }

    std::string sid = std::to_string(account_id);
    DbPermScope sc;
    scopeFromGroupsLocked(db_, "client", sid, sc);
    std::string ports = subjectPortsLocked(db_, "client", sid);
    std::vector<PortRange> disabledPorts = disabledPortRanges(db_);
    std::set<std::string> disabledTtys = disabledTtyPatterns(db_);
    auto has = [&](const char* k) { return sc.super || sc.resources.count(k) > 0; };

    json groups = json::array();
    st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT g.name FROM perm_group_members m JOIN perm_groups g ON g.id=m.group_id"
            " WHERE m.subject_type='client' AND m.subject_id=? ORDER BY g.name",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) groups.push_back(dbColText(st, 0));
    }
    sqlite3_finalize(st);

    json devices = json::array();
    if (sc.super || sc.all_devices) {
        st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT devid FROM res_devices WHERE enabled=1 ORDER BY devid", -1, &st,
                               nullptr) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) devices.push_back(dbColText(st, 0));
        }
        sqlite3_finalize(st);
    } else {
        for (const auto& d : sc.devices) devices.push_back(d);
    }

    json resources = json::array();
    if (sc.super) {
        resources.push_back("*");
    } else {
        for (const auto& k : sc.resources) resources.push_back(k);
    }

    json caps = json::object();
    ClientCaps cp = capsForScope(sc, ports, disabledPorts, disabledTtys);
    caps["tcp_ports"] = cp.ports;
    caps["shell"] = cp.shell ? "1" : "0";
    caps["tty"] = cp.tty;
    caps["tty_write"] = cp.tty_write ? "1" : "0";
    caps["file"] = cp.file == 2 ? "rw" : cp.file == 1 ? "ro" : "none";
    caps["svc"] = cp.svc ? "1" : "0";
    caps["sysinfo"] = cp.view ? "1" : "0";
    caps["metrics"] = cp.view ? "1" : "0";
    caps["config"] = has("device.caps.write") ? "1" : "0";
    caps["web"] = cp.view ? "1" : "0";

    json out;
    out["client"] = user;
    out["status"] = status;
    out["has_groups"] = sc.has_groups;
    out["super"] = sc.super;
    out["groups"] = groups;
    out["devices"] = devices;
    out["resources"] = resources;
    out["caps"] = caps;
    json_out = out.dump();
    return true;
}

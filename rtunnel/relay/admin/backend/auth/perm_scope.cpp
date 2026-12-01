// 有效授权与设备资源：组/角色/令牌/客户端的作用域求值，端口与设备范围包含判断。
#include "auth/perm_internal.hpp"

#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

using nlohmann::json;

// ---------------------------------------------------------------- 有效授权与设备资源


DbPermScope scopeIntersect(const DbPermScope& a, const DbPermScope& b) {    if (a.super) return b;
    if (b.super) return a;
    DbPermScope r;
    r.has_groups = a.has_groups || b.has_groups;
    r.all_devices = a.all_devices && b.all_devices;
    r.global_scope = a.global_scope && b.global_scope;
    for (const auto& k : a.resources)
        if (b.resources.count(k)) r.resources.insert(k);
    if (r.all_devices) {
        r.devices.clear();
    } else if (a.all_devices) {
        r.devices = b.devices;
    } else if (b.all_devices) {
        r.devices = a.devices;
    } else {
        for (const auto& d : a.devices)
            if (b.devices.count(d)) r.devices.insert(d);
    }
    // 端口范围取交集：令牌分组只能收窄，不能超出归属账号
    std::vector<PortRange> pr;
    for (auto& x : parsePorts(a.ports))
        for (auto& y : parsePorts(b.ports)) {
            int lo = std::max(x.lo, y.lo), hi = std::min(x.hi, y.hi);
            if (lo <= hi) {
                PortRange r2;
                r2.lo = lo;
                r2.hi = hi;
                pr.push_back(r2);
            }
        }
    r.ports = joinRanges(pr);
    return r;
}

// 某个主体（user/atk/client/rtk）所有权限组的并集
void scopeFromGroupsLocked(sqlite3* db, const char* type, const std::string& id, DbPermScope& out) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT g.id,g.super,g.all_devices,g.global_scope FROM perm_group_members m"
            " JOIN perm_groups g ON g.id=m.group_id"
            " WHERE m.subject_type=? AND m.subject_id=?",
            -1, &st, nullptr) != SQLITE_OK)
        return;
    sqlite3_bind_text(st, 1, type, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
        out.has_groups = true;
        if (sqlite3_column_int(st, 1) != 0) out.super = true;
        if (sqlite3_column_int(st, 2) != 0) out.all_devices = true;
        if (sqlite3_column_int(st, 3) != 0) out.global_scope = true;
    }
    sqlite3_finalize(st);
    if (!out.has_groups) return;

    // 资源（停用的资源不生效）
    st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT DISTINCT r.resource_key FROM perm_group_members m"
            " JOIN perm_group_resources r ON r.group_id=m.group_id AND r.allowed=1"
            " JOIN perm_resources p ON p.key=r.resource_key AND p.enabled=1"
            " WHERE m.subject_type=? AND m.subject_id=?",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, type, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            std::string k = dbColText(st, 0);
            if (!k.empty()) out.resources.insert(k);
        }
    }
    sqlite3_finalize(st);

    // 设备（禁用设备不生效）
    st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT DISTINCT d.devid FROM perm_group_members m"
            " JOIN perm_group_devices d ON d.group_id=m.group_id"
            " LEFT JOIN res_devices rd ON rd.devid=d.devid"
            " WHERE m.subject_type=? AND m.subject_id=? AND (rd.devid IS NULL OR rd.enabled=1)",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, type, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) out.devices.insert(dbColText(st, 0));
    }
    sqlite3_finalize(st);

    out.ports = subjectPortsLocked(db, type, id);
}

// 主体所有权限组 ports 的并集（只计入真正授予 device.port 的组）。
// 没有端口转发能力的组即使带了 ports（新建组默认 "*"）也不能放大别人的端口范围。
std::string subjectPortsLocked(sqlite3* db, const char* type, const std::string& id) {
    sqlite3_stmt* st = nullptr;
    // 超级组不写 perm_group_resources（super 列就代表全部资源），按下面那条 SQL 它的端口会被
    // 算成空集：super 账号转发设备 Web / 新建带端口的组都会被判 "port not allowed"。
    if (sqlite3_prepare_v2(db,
            "SELECT 1 FROM perm_group_members m JOIN perm_groups g ON g.id=m.group_id"
            " WHERE m.subject_type=? AND m.subject_id=? AND g.super=1",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, type, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        bool is_super = sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
        if (is_super) return "*";
    }
    st = nullptr;
    std::vector<PortRange> rs;
    if (sqlite3_prepare_v2(db,
            "SELECT g.ports FROM perm_group_members m JOIN perm_groups g ON g.id=m.group_id"
            " WHERE m.subject_type=? AND m.subject_id=?"
            " AND EXISTS(SELECT 1 FROM perm_group_resources r WHERE r.group_id=g.id"
            "             AND r.resource_key='device.port' AND r.allowed=1)",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, type, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            for (auto& r : parsePorts(dbColText(st, 0))) rs.push_back(r);
        }
    }
    sqlite3_finalize(st);
    return joinRanges(rs);
}



// 端口范围包含：target 的每个端口都要被 allowed 覆盖（先归一化 allowed，避免重复计数）
// 全局资源键：不受设备范围约束，只有 all_devices / super 才能生效
bool permIsGlobal(const std::string& key) { return permIsGlobalKey(key); }

bool adminPortsCovered(const std::string& allowed, const std::string& target) {    std::vector<PortRange> want = parsePorts(target);
    if (want.empty()) return true;   // 不授予任何端口
    std::vector<PortRange> have = parsePorts(joinRanges(parsePorts(allowed)));
    if (have.empty()) return false;
    for (auto& w : want) {
        int need = w.hi - w.lo + 1, got = 0;
        for (auto& h : have) {
            int lo = std::max(w.lo, h.lo), hi = std::min(w.hi, h.hi);
            if (lo <= hi) got += hi - lo + 1;
        }
        if (got < need) return false;
    }
    return true;
}

bool dbPermCovers(const DbPermScope& a, const DbPermScope& b) {
    if (a.super) return true;
    if (b.super) return false;
    if (b.global_scope && !a.global_scope) return false;
    for (const auto& k : b.resources)
        if (!a.resources.count(k)) return false;
    if (b.all_devices) {
        if (!a.all_devices) return false;
    } else if (!a.all_devices) {
        for (const auto& d : b.devices)
            if (!a.devices.count(d)) return false;
    }
    return adminPortsCovered(a.ports, b.ports);
}

bool AdminDb::permGroupBuiltin(long long id, std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    key.clear();
    if (sqlite3_prepare_v2(db_, "SELECT builtin_key FROM perm_groups WHERE id=?", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool found = sqlite3_step(st) == SQLITE_ROW;
    if (found) key = dbColText(st, 0);
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::permRoleScope(const std::string& role, DbPermScope& out) {
    long long gid = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT id FROM perm_groups WHERE builtin_key=?", -1, &st, nullptr) ==
            SQLITE_OK) {
            sqlite3_bind_text(st, 1, role.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) gid = sqlite3_column_int64(st, 0);
        }
        sqlite3_finalize(st);
    }
    if (gid <= 0) {
        out = DbPermScope();
        return false;
    }
    return permGroupScope(gid, out);
}

bool AdminDb::permGroupScope(long long id, DbPermScope& out) {
    out = DbPermScope();
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT super,all_devices,global_scope,ports FROM perm_groups WHERE id=?",
                           -1, &st, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        return false;
    }
    out.super = sqlite3_column_int(st, 0) != 0;
    out.all_devices = sqlite3_column_int(st, 1) != 0;
    out.global_scope = sqlite3_column_int(st, 2) != 0;
    out.ports = dbColText(st, 3);
    out.has_groups = true;
    sqlite3_finalize(st);

    st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT resource_key FROM perm_group_resources WHERE group_id=? AND allowed=1",
                           -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        while (sqlite3_step(st) == SQLITE_ROW) out.resources.insert(dbColText(st, 0));
    }
    sqlite3_finalize(st);

    st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT devid FROM perm_group_devices WHERE group_id=?", -1, &st, nullptr) ==
        SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        while (sqlite3_step(st) == SQLITE_ROW) out.devices.insert(dbColText(st, 0));
    }
    sqlite3_finalize(st);
    // 没有端口转发能力时，ports 不参与授予范围比较，避免误报“端口越界”
    if (!out.super && !out.resources.count("device.port")) out.ports.clear();
    return true;
}

bool AdminDb::permScopeOfUser(long long user_id, DbPermScope& out) {
    out = DbPermScope();
    std::lock_guard<std::mutex> lk(mu_);
    scopeFromGroupsLocked(db_, "user", std::to_string(user_id), out);
    return true;
}

bool AdminDb::permScopeOfAdminToken(long long token_id, long long user_id, DbPermScope& out) {
    DbPermScope owner;
    permScopeOfUser(user_id, owner);
    DbPermScope tok;
    bool explicit_groups = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        scopeFromGroupsLocked(db_, "atk", std::to_string(token_id), tok);
        explicit_groups = tokenGroupsExplicitLocked(db_, "admin_tokens", token_id);
    }
    // 从未分组 = 继承归属账号；绑定过组（含清空）= 只能收窄，空组等于无权限
    bool scoped = tok.has_groups || explicit_groups;
    out = scoped ? scopeIntersect(owner, tok) : owner;
    out.token_groups = scoped;
    return true;
}

bool AdminDb::permScopeOfClient(long long account_id, DbPermScope& out) {
    out = DbPermScope();
    std::lock_guard<std::mutex> lk(mu_);
    scopeFromGroupsLocked(db_, "client", std::to_string(account_id), out);
    return true;
}

bool AdminDb::permScopeOfClientToken(long long token_id, long long account_id, DbPermScope& out) {
    DbPermScope owner;
    permScopeOfClient(account_id, owner);
    DbPermScope tok;
    bool explicit_groups = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        scopeFromGroupsLocked(db_, "rtk", std::to_string(token_id), tok);
        explicit_groups = tokenGroupsExplicitLocked(db_, "client_tokens", token_id);
    }
    bool scoped = tok.has_groups || explicit_groups;
    out = scoped ? scopeIntersect(owner, tok) : owner;
    out.token_groups = scoped;
    return true;
}

bool AdminDb::resDeviceSync(const std::string& devid, const std::string& name, const std::string& version,
                            int online, long long seen_ms) {
    if (devid.empty() || devid.size() > 128) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO res_devices(devid,name,version,online,last_seen_ms,enabled,source,updated_ms)"
            " VALUES(?,?,?,?,?,1,'agent',?)"
            " ON CONFLICT(devid) DO UPDATE SET version=excluded.version,online=excluded.online,"
            " last_seen_ms=excluded.last_seen_ms,updated_ms=excluded.updated_ms,"
            " name=CASE WHEN excluded.name!='' THEN excluded.name ELSE res_devices.name END",
            -1, &st, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, version.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 4, online ? 1 : 0);
    sqlite3_bind_int64(st, 5, seen_ms);
    sqlite3_bind_int64(st, 6, nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::resDevicesSyncOnline(const std::vector<std::pair<std::string, std::string>>& online,
                                   long long seen_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    // 按版本分组：版本号只有几种，一组一条 upsert；组内 devid 用一个 JSON 数组经
    // json_each 展开。比临时表少一次建表 + 10 万次 bind（实测 180ms → 90ms），
    // 也避开了 SQLite 的绑定变量上限。
    std::map<std::string, json> by_version;
    for (const auto& kv : online) by_version[kv.second].push_back(kv.first);
    long long now = nowMs();
    if (!exec("BEGIN IMMEDIATE", e)) return false;
    for (auto& g : by_version) {
        std::string blob = g.second.dump();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO res_devices(devid,name,version,online,last_seen_ms,enabled,source,updated_ms)"
                " SELECT value,'',?,1,?,1,'agent',? FROM json_each(?) WHERE true"
                " ON CONFLICT(devid) DO UPDATE SET version=excluded.version, online=1,"
                " last_seen_ms=excluded.last_seen_ms, updated_ms=excluded.updated_ms",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            return false;
        }
        sqlite3_bind_text(st, 1, g.first.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, seen_ms);
        sqlite3_bind_int64(st, 3, now);
        sqlite3_bind_text(st, 4, blob.c_str(), -1, SQLITE_TRANSIENT);
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) {
            exec("ROLLBACK", e);
            return false;
        }
    }
    // 离线标记用时间而不是 NOT IN 10 万个 devid：上面刚把在线设备的 last_seen_ms
    // 写成 seen_ms，比它旧的 online=1 就是这次没见到的（44ms → 4ms）。
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE res_devices SET online=0"
                                 " WHERE online=1 AND last_seen_ms < ?",
                           -1, &st, nullptr) != SQLITE_OK) {
        exec("ROLLBACK", e);
        return false;
    }
    sqlite3_bind_int64(st, 1, seen_ms);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        exec("ROLLBACK", e);
        return false;
    }
    return exec("COMMIT", e);
}

bool AdminDb::resDevicesRefreshSeen(long long seen_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE res_devices SET last_seen_ms=?, updated_ms=?"
                                 " WHERE online=1",
                           -1, &st, nullptr) != SQLITE_OK)
        return false;
    long long now = nowMs();
    sqlite3_bind_int64(st, 1, seen_ms);
    sqlite3_bind_int64(st, 2, now);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::resDevicesMetaList(std::vector<DeviceMeta>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT devid,name,version,online,last_seen_ms,enabled FROM res_devices",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    out.clear();
    while (sqlite3_step(st) == SQLITE_ROW) {
        DeviceMeta m;
        m.devid = dbColText(st, 0);
        m.name = dbColText(st, 1);
        m.version = dbColText(st, 2);
        m.online = sqlite3_column_int(st, 3) != 0;
        m.last_seen_ms = (long long)sqlite3_column_int64(st, 4);
        m.enabled = sqlite3_column_int(st, 5) != 0;
        out.push_back(std::move(m));
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::resDeviceGet(const std::string& devid, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT devid,name,version,online,last_seen_ms,enabled FROM res_devices WHERE devid=?",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_ROW;
    if (ok) {
        json j;
        j["devid"] = dbColText(st, 0);
        j["name"] = dbColText(st, 1);
        j["version"] = dbColText(st, 2);
        j["online"] = sqlite3_column_int(st, 3) != 0;
        j["last_seen_ms"] = (long long)sqlite3_column_int64(st, 4);
        j["enabled"] = sqlite3_column_int(st, 5) != 0;
        json_out = j.dump();
    }
    sqlite3_finalize(st);
    return ok;
}

// 只改显示名：设备页重命名不应该把 enabled 重置成 true，也不该把 source 改成 manual
bool AdminDb::resDeviceRename(const std::string& devid, const std::string& name, std::string& err) {
    if (devid.empty()) {
        err = "bad devid";
        return false;
    }
    if (name.size() > 64) {
        err = "命名最多 64 个字符";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO res_devices(devid,name,version,online,last_seen_ms,enabled,source,updated_ms)"
            " VALUES(?,?,'',0,0,1,'manual',?)"
            " ON CONFLICT(devid) DO UPDATE SET name=excluded.name,updated_ms=excluded.updated_ms",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = sqlite3_errmsg(db_);
    return ok;
}

bool AdminDb::resDevicesPage(const std::string& q, int page, int page_size, std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 200) page_size = 200;
    std::lock_guard<std::mutex> lk(mu_);
    std::string where;
    // tenants 也有 name，必须带别名限定，否则 join 后列名歧义
    if (!q.empty()) where = " WHERE d.devid LIKE ? OR d.name LIKE ?";
    long long total = 0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, ("SELECT COUNT(*) FROM res_devices d" + where).c_str(), -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    if (!q.empty()) {
        std::string like = "%" + q + "%";
        sqlite3_bind_text(st, 1, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, like.c_str(), -1, SQLITE_TRANSIENT);
    }
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);

    std::string sql =
        "SELECT d.devid,d.name,d.version,d.online,d.last_seen_ms,d.enabled,d.source,"
        "(SELECT COUNT(*) FROM perm_group_devices g WHERE g.devid=d.devid),"
        "d.tenant_id,COALESCE(t.name,'')"
        " FROM res_devices d LEFT JOIN tenants t ON t.id=d.tenant_id" + where +
        " ORDER BY d.devid LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = 1;
    if (!q.empty()) {
        std::string like = "%" + q + "%";
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
    }
    sqlite3_bind_int(st, idx++, page_size);
    sqlite3_bind_int(st, idx++, (page - 1) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j;
        j["devid"] = dbColText(st, 0);
        j["name"] = dbColText(st, 1);
        j["version"] = dbColText(st, 2);
        j["online"] = sqlite3_column_int(st, 3) != 0;
        j["last_seen_ms"] = (long long)sqlite3_column_int64(st, 4);
        j["enabled"] = sqlite3_column_int(st, 5) != 0;
        j["source"] = dbColText(st, 6);
        j["group_count"] = (int)sqlite3_column_int(st, 7);
        j["tenant_id"] = (long long)sqlite3_column_int64(st, 8);
        j["tenant_name"] = dbColText(st, 9);
        items.push_back(j);
    }
    sqlite3_finalize(st);
    json out;
    out["kind"] = "devices";
    out["page"] = page;
    out["page_size"] = page_size;
    out["total"] = total;
    out["items"] = items;
    json_out = out.dump();
    return true;
}

bool AdminDb::resDeviceUpdate(const std::string& devid, const std::string& name, int enabled,
                              std::string& err) {
    if (devid.empty()) {
        err = "bad devid";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 允许手工登记尚未上线的设备；已存在的设备只改显示名与启用状态
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO res_devices(devid,name,version,online,last_seen_ms,enabled,source,updated_ms)"
            " VALUES(?,?,'',0,0,?,'manual',?)"
            " ON CONFLICT(devid) DO UPDATE SET name=excluded.name,enabled=excluded.enabled,"
            " source='manual',updated_ms=excluded.updated_ms",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, enabled ? 1 : 0);
    sqlite3_bind_int64(st, 4, nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = sqlite3_errmsg(db_);
    return ok;
}

bool AdminDb::permSubjects(std::string& json_out) {
    json arr = json::array();
    auto groupNames = [&](const char* type, const std::string& id) {
        json gs = json::array();
        std::lock_guard<std::mutex> lk(mu_);
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT g.id,g.name FROM perm_group_members m JOIN perm_groups g ON g.id=m.group_id"
                " WHERE m.subject_type=? AND m.subject_id=? ORDER BY g.id",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, type, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
            while (sqlite3_step(st) == SQLITE_ROW) {
                json j;
                j["id"] = (long long)sqlite3_column_int64(st, 0);
                j["name"] = dbColText(st, 1);
                gs.push_back(j);
            }
        }
        sqlite3_finalize(st);
        return gs;
    };
    auto base = [&](const char* type, const std::string& id, const std::string& name,
                    const std::string& detail, const std::string& status, const DbPermScope& sc) {
        json j;
        j["type"] = type;
        j["id"] = id;
        j["name"] = name;
        j["detail"] = detail;
        j["status"] = status;
        j["groups"] = groupNames(type, id);
        j["super"] = sc.super;
        j["all_devices"] = sc.all_devices;
        j["resource_count"] = (int)sc.resources.size();
        j["device_count"] = sc.all_devices || sc.super ? -1 : (int)sc.devices.size();
        return j;
    };
    // 账号
    {
        std::vector<std::tuple<long long, std::string, std::string, std::string>> list;
        {
            std::lock_guard<std::mutex> lk(mu_);
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_, "SELECT id,username,role,status FROM users ORDER BY id", -1, &st,
                                   nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW)
                    list.emplace_back(sqlite3_column_int64(st, 0), dbColText(st, 1), dbColText(st, 2),
                                      dbColText(st, 3));
            }
            sqlite3_finalize(st);
        }
        for (auto& u : list) {
            DbPermScope sc;
            permScopeOfUser(std::get<0>(u), sc);
            arr.push_back(base("user", std::to_string(std::get<0>(u)), std::get<1>(u), "角色 " + std::get<2>(u),
                               std::get<3>(u), sc));
        }
    }
    // atk
    {
        std::vector<std::tuple<long long, long long, std::string, std::string, std::string, std::string>>
            list;
        {
            std::lock_guard<std::mutex> lk(mu_);
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "SELECT t.id,t.user_id,t.name,t.token_prefix,t.username,t.status FROM admin_tokens t"
                    " ORDER BY t.id",
                    -1, &st, nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW)
                    list.emplace_back(sqlite3_column_int64(st, 0), sqlite3_column_int64(st, 1),
                                      dbColText(st, 2), dbColText(st, 3), dbColText(st, 4), dbColText(st, 5));
            }
            sqlite3_finalize(st);
        }
        for (auto& x : list) {
            DbUser u;
            std::string uname = std::get<4>(x), role = "viewer";
            {
                std::lock_guard<std::mutex> lk(mu_);
                sqlite3_stmt* st = nullptr;
                if (sqlite3_prepare_v2(db_, "SELECT role FROM users WHERE id=?", -1, &st, nullptr) ==
                    SQLITE_OK) {
                    sqlite3_bind_int64(st, 1, std::get<1>(x));
                    if (sqlite3_step(st) == SQLITE_ROW) role = dbColText(st, 0);
                }
                sqlite3_finalize(st);
            }
            DbPermScope sc;
            permScopeOfAdminToken(std::get<0>(x), std::get<1>(x), sc);
            std::string nm = std::get<2>(x).empty() ? std::get<3>(x) : std::get<2>(x);
            json j = base("atk", std::to_string(std::get<0>(x)), nm, "归属 " + uname, std::get<5>(x), sc);
            // 令牌可选组限定在归属账号已有的组，避免界面出现「选了也没用」的选项
            std::vector<long long> og;
            permGroupsOfUser(std::get<1>(x), og);
            j["owner_groups"] = og;
            arr.push_back(j);
        }
    }
    // 接入账号
    {
        std::vector<std::tuple<long long, std::string, std::string, std::string>> list;
        {
            std::lock_guard<std::mutex> lk(mu_);
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_, "SELECT id,username,display_name,status FROM client_accounts ORDER BY id",
                                   -1, &st, nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW)
                    list.emplace_back(sqlite3_column_int64(st, 0), dbColText(st, 1), dbColText(st, 2),
                                      dbColText(st, 3));
            }
            sqlite3_finalize(st);
        }
        for (auto& c : list) {
            DbPermScope sc;
            permScopeOfClient(std::get<0>(c), sc);
            arr.push_back(base("client", std::to_string(std::get<0>(c)), std::get<1>(c), std::get<2>(c),
                               std::get<3>(c), sc));
        }
    }
    // rtk
    {
        std::vector<std::tuple<long long, long long, std::string, std::string, std::string, std::string>>
            list;
        {
            std::lock_guard<std::mutex> lk(mu_);
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "SELECT t.id,t.account_id,t.name,t.token_prefix,a.username,t.status FROM client_tokens t"
                    " JOIN client_accounts a ON a.id=t.account_id ORDER BY t.id",
                    -1, &st, nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW)
                    list.emplace_back(sqlite3_column_int64(st, 0), sqlite3_column_int64(st, 1),
                                      dbColText(st, 2), dbColText(st, 3), dbColText(st, 4), dbColText(st, 5));
            }
            sqlite3_finalize(st);
        }
        for (auto& x : list) {
            DbPermScope sc;
            permScopeOfClientToken(std::get<0>(x), std::get<1>(x), sc);
            std::string nm = std::get<2>(x).empty() ? std::get<3>(x) : std::get<2>(x);
            json j = base("rtk", std::to_string(std::get<0>(x)), nm, "归属 " + std::get<4>(x),
                          std::get<5>(x), sc);
            std::vector<long long> og;
            permGroupsOfClient(std::get<1>(x), og);
            j["owner_groups"] = og;
            arr.push_back(j);
        }
    }
    json_out = arr.dump();
    return true;
}

bool AdminDb::permGroupsOfSubject(const std::string& type, const std::string& id,
                                  std::vector<long long>& ids) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT group_id FROM perm_group_members WHERE subject_type=? AND subject_id=?"
            " ORDER BY group_id",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, type.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) ids.push_back(sqlite3_column_int64(st, 0));
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::permSetSubjectGroups(const std::string& type, const std::string& id,
                                   const std::vector<long long>& ids, std::string& err) {
    if (type != "user" && type != "atk" && type != "client" && type != "rtk") {
        err = "bad subject type";
        return false;
    }
    if (id.empty() || id.size() > 64) {
        err = "bad subject id";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    if (!exec("BEGIN", e)) { err = e; return false; }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_members WHERE subject_type=? AND subject_id=?", -1, &st,
                           nullptr) != SQLITE_OK) {
        exec("ROLLBACK", e);
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, type.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
    for (long long gid : ids) {
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
                " VALUES(?,?,?,?)",
                -1, &st, nullptr) != SQLITE_OK) {
            exec("ROLLBACK", e);
            err = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_int64(st, 1, gid);
        sqlite3_bind_text(st, 2, type.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 4, nowMs());
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) {
            exec("ROLLBACK", e);
            err = "写入权限组失败";
            return false;
        }
    }
    if (type == "user") syncUserRoleLocked(db_, id);
    if (type == "atk" || type == "rtk") {
        // 显式换组（包括清空）：之后组为空即无权限，不再继承归属账号
        const char* table = type == "atk" ? "admin_tokens" : "client_tokens";
        std::string sql = std::string("UPDATE ") + table + " SET groups_explicit=1 WHERE id=?";
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, atoll(id.c_str()));
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
    }
    if (!superMembersExistLocked(db_)) {
        exec("ROLLBACK", e);
        err = "超级管理员组至少保留一个成员";
        return false;
    }
    exec("COMMIT", e);
    return true;
}

bool AdminDb::resDevicesMarkOffline(const std::vector<std::string>& online) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql = "UPDATE res_devices SET online=0 WHERE devid NOT IN (";
    if (online.empty()) sql += "''";
    else {
        for (size_t i = 0; i < online.size(); i++) sql += (i ? ",?" : "?");
    }
    sql += ")";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    for (size_t i = 0; i < online.size(); i++)
        sqlite3_bind_text(st, (int)i + 1, online[i].c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::permSubjectExists(const std::string& type, const std::string& id) {
    // 只接受数字串：组表里 user/atk/rtk/client 的 subject_id 都是主键，不接受用户名
    if (id.empty() || id.size() > 20) return false;
    for (char c : id)
        if (c < '0' || c > '9') return false;
    const char* table = nullptr;
    if (type == "user") table = "users";
    else if (type == "atk") table = "admin_tokens";
    else if (type == "rtk") table = "client_tokens";
    else if (type == "client") table = "client_accounts";
    else return false;
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql = std::string("SELECT 1 FROM ") + table + " WHERE id=?";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, atoll(id.c_str()));
    bool found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return found;
}

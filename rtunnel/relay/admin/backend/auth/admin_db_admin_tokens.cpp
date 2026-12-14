// 管理台账号 API Token（admin_tokens）的存取。
// 与接入账号 Token 一致：只落库 SHA-256 与前缀，明文仅在创建/轮换时返回一次。
// 资源权限组：perm_group_members(subject_type='atk')，subject_id 为 token id 的十进制字符串。
#include "core/admin_db.hpp"
#include "common/sha256.hpp"
#include "common/token_util.hpp"
#include "../../../common/device_fp.hpp"
#include "cpputil/json.hpp"
#include "sqlite3.h"

using nlohmann::json;

namespace {

json tokenJson(sqlite3_stmt* st) {
    json t;
    t["id"] = dbColInt(st, 0);
    t["user_id"] = dbColInt(st, 1);
    t["username"] = dbColText(st, 2);
    t["name"] = dbColText(st, 3);
    t["token_prefix"] = dbColText(st, 4);
    t["status"] = dbColText(st, 5);
    t["expires_at_ms"] = dbColInt(st, 6);
    t["created_by"] = dbColText(st, 7);
    t["created_ms"] = dbColInt(st, 8);
    t["last_used_ms"] = dbColInt(st, 9);
    t["last_used_ip"] = dbColText(st, 10);
    t["revoked_ms"] = dbColInt(st, 11);
    t["group_count"] = dbColInt(st, 12);
    t["groups"] = dbColText(st, 13);
    t["role"] = dbColText(st, 14);
    t["purpose"] = dbColText(st, 15);
    t["variant"] = dbColText(st, 16);
    return t;
}

const char* kTokenSelect =
    "SELECT t.id,t.user_id,t.username,t.name,t.token_prefix,t.status,t.expires_at_ms,"
    "t.created_by,t.created_ms,t.last_used_ms,t.last_used_ip,t.revoked_ms,"
    "(SELECT COUNT(*) FROM perm_group_members m WHERE m.subject_type='atk' "
    " AND m.subject_id=CAST(t.id AS TEXT)),"
    "(SELECT GROUP_CONCAT(g.name, ', ') FROM perm_group_members m JOIN perm_groups g ON g.id=m.group_id "
    " WHERE m.subject_type='atk' AND m.subject_id=CAST(t.id AS TEXT)),"
    "COALESCE(u.role,''),t.purpose,t.variant "
    "FROM admin_tokens t LEFT JOIN users u ON u.id=t.user_id";

// 读取 token 归属，用于权限判断
bool tokenOwner(sqlite3* db, long long id, long long& user_id, std::string& username,
                std::string& status, std::string& err) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT user_id,username,status FROM admin_tokens WHERE id=?",
                           -1, &st, nullptr) != SQLITE_OK) {
        err = "db error";
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        err = "token not found";
        return false;
    }
    user_id = dbColInt(st, 0);
    username = dbColText(st, 1);
    status = dbColText(st, 2);
    sqlite3_finalize(st);
    return true;
}

} // namespace

bool AdminDb::adminTokenList(long long user_id, const std::string& q, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql = kTokenSelect;
    bool where = false;
    if (user_id > 0) {
        sql += " WHERE t.user_id=?";
        where = true;
    }
    if (!q.empty()) {
        sql += where ? " AND" : " WHERE";
        sql += " (t.name LIKE ? OR t.username LIKE ? OR t.token_prefix LIKE ?)";
    }
    sql += " ORDER BY t.id DESC";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = 1;
    if (user_id > 0) sqlite3_bind_int64(st, idx++, user_id);
    if (!q.empty()) {
        std::string like = "%" + q + "%";
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
    }
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) arr.push_back(tokenJson(st));
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::adminTokenCreate(long long user_id, const std::string& username,
                               const DbTokenSpec& spec, const std::string& by, int max_per_user,
                               std::string& plain_out, std::string& json_out, std::string& err) {
    if (spec.name.size() > 64) { err = "名称过长"; return false; }
    std::lock_guard<std::mutex> lk(mu_);

    // 归属账号必须存在且启用；username 以库内为准
    std::string uname, ustatus;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT username,status FROM users WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
        err = "db error";
        return false;
    }
    sqlite3_bind_int64(st, 1, user_id);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); err = "账号不存在"; return false; }
    uname = dbColText(st, 0);
    ustatus = dbColText(st, 1);
    sqlite3_finalize(st);
    if (ustatus != "active") { err = "账号已停用"; return false; }
    if (!username.empty() && username != uname) { err = "账号不匹配"; return false; }

    int n = 0;
    // 一键安装会顺手建设备/安装令牌，不能占账号的 API Token 名额
    if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM admin_tokens WHERE user_id=?"
                                " AND status!='revoked' AND purpose=''",
                           -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, user_id);
        if (sqlite3_step(st) == SQLITE_ROW) n = (int)dbColInt(st, 0);
    }
    sqlite3_finalize(st);
    if (max_per_user > 0 && n >= max_per_user) {
        err = "该账号 Token 数已达上限 " + std::to_string(max_per_user);
        return false;
    }

    plain_out = rtutil::newAdminToken();
    if (plain_out.empty()) { err = "随机数不可用"; return false; }
    std::string hash = rtutil::sha256Hex(plain_out);
    std::string prefix = rtutil::tokenPrefix(plain_out);

    const char* sql =
        "INSERT INTO admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
        "expires_at_ms,created_by,created_ms) VALUES(?,?,?,?,?,'active',?,?,?)";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    sqlite3_bind_int64(st, 1, user_id);
    sqlite3_bind_text(st, 2, uname.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, spec.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, prefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, spec.expires_at_ms);
    sqlite3_bind_text(st, 7, by.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 8, nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) err = sqlite3_errmsg(db_);
    sqlite3_finalize(st);
    if (!ok) return false;
    long long id = sqlite3_last_insert_rowid(db_);

    sqlite3_stmt* q = nullptr;
    std::string qsql = std::string(kTokenSelect) + " WHERE t.id=?";
    if (sqlite3_prepare_v2(db_, qsql.c_str(), -1, &q, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(q, 1, id);
        if (sqlite3_step(q) == SQLITE_ROW) json_out = tokenJson(q).dump();
        sqlite3_finalize(q);
    }
    return true;
}

bool AdminDb::adminTokenCreateDevice(long long user_id, const std::string& name,
                                    const std::string& variant, const std::string& by,
                                    std::string& plain_out, long long& id_out, std::string& err) {
    if (variant != "lite" && variant != "web") { err = "variant 只能是 lite/web"; return false; }
    plain_out = rtutil::newDeviceToken();
    if (plain_out.empty()) { err = "随机数不可用"; return false; }

    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "INSERT INTO admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
        "expires_at_ms,created_by,created_ms,purpose,variant) "
        "SELECT ?,username,?,?,?,'active',0,?,?, 'device',? FROM users WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    std::string hash = rtutil::sha256Hex(plain_out);
    std::string prefix = rtutil::tokenPrefix(plain_out);
    sqlite3_bind_int64(st, 1, user_id);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, prefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, by.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, nowMs());
    sqlite3_bind_text(st, 7, variant.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 8, user_id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) err = sqlite3_errmsg(db_);
    sqlite3_finalize(st);
    if (!ok) return false;
    id_out = sqlite3_last_insert_rowid(db_);
    return true;
}

bool AdminDb::adminTokenCreateInstall(long long user_id, const std::string& username,
                                     const std::string& name, const std::string& variant,
                                     long long expires_at_ms, const std::string& by,
                                     std::string& plain_out, std::string& dtk_out,
                                     std::string& json_out, std::string& err) {
    if (variant != "lite" && variant != "web" && variant != "relay") {
        err = "variant 只能是 lite/web/relay";
        return false;
    }
    const bool relay = (variant == "relay");
    std::string uname, ustatus;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT username,status FROM users WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
        err = "db error";
        return false;
    }
    sqlite3_bind_int64(st, 1, user_id);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); err = "账号不存在"; return false; }
    uname = dbColText(st, 0);
    ustatus = dbColText(st, 1);
    sqlite3_finalize(st);
    if (ustatus != "active") { err = "账号已停用"; return false; }
    if (!username.empty() && username != uname) { err = "账号不匹配"; return false; }

    // 先建设备令牌（dtk）：它长期有效，让设备每次签到都能证明身份；
    // 安装 atk 到期只影响“再装一台”，不影响已装设备的连接。
    // relay 不是设备：没有 dtk，device_token_id 保持 0。
    plain_out = rtutil::newAdminToken();
    if (plain_out.empty()) { err = "随机数不可用"; return false; }
    long long dtk_id = 0;
    if (!relay) {
        dtk_out = rtutil::newDeviceToken();
        if (dtk_out.empty()) { err = "随机数不可用"; return false; }
        std::string dhash = rtutil::sha256Hex(dtk_out);
        std::string dprefix = rtutil::tokenPrefix(dtk_out);
        const char* dsql =
            "INSERT INTO admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
            "expires_at_ms,created_by,created_ms,purpose,variant) "
            "VALUES(?,?,?,?,?,'active',0,?,?,'device',?)";
        if (sqlite3_prepare_v2(db_, dsql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
        std::string dname = "设备令牌 " + variant;
        sqlite3_bind_int64(st, 1, user_id);
        sqlite3_bind_text(st, 2, uname.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, dname.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, dhash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 5, dprefix.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 6, by.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 7, nowMs());
        sqlite3_bind_text(st, 8, variant.c_str(), -1, SQLITE_TRANSIENT);
        bool dok = sqlite3_step(st) == SQLITE_DONE;
        if (!dok) err = sqlite3_errmsg(db_);
        sqlite3_finalize(st);
        if (!dok) return false;
        dtk_id = sqlite3_last_insert_rowid(db_);
    }

    std::string hash = rtutil::sha256Hex(plain_out);
    std::string prefix = rtutil::tokenPrefix(plain_out);

    const char* sql =
        "INSERT INTO admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
        "expires_at_ms,created_by,created_ms,purpose,variant,device_token_id) "
        "VALUES(?,?,?,?,?,'active',?,?,?,'install',?,?)";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    sqlite3_bind_int64(st, 1, user_id);
    sqlite3_bind_text(st, 2, uname.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, prefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, expires_at_ms);
    sqlite3_bind_text(st, 7, by.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 8, nowMs());
    sqlite3_bind_text(st, 9, variant.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 10, dtk_id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) err = sqlite3_errmsg(db_);
    sqlite3_finalize(st);
    if (!ok) return false;
    long long id = sqlite3_last_insert_rowid(db_);

    sqlite3_stmt* q = nullptr;
    std::string qsql = std::string(kTokenSelect) + " WHERE t.id=?";
    if (sqlite3_prepare_v2(db_, qsql.c_str(), -1, &q, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(q, 1, id);
        if (sqlite3_step(q) == SQLITE_ROW) json_out = tokenJson(q).dump();
        sqlite3_finalize(q);
    }
    return true;
}

bool AdminDb::adminTokenInstallAuth(const std::string& hash, long long now_ms, std::string& variant,
                                    long long& token_id, long long& device_token_id,
                                    std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "SELECT t.id,t.status,t.expires_at_ms,t.revoked_ms,t.purpose,t.variant,u.status,"
        "t.device_token_id FROM admin_tokens t JOIN users u ON u.id=t.user_id WHERE t.token_hash=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    sqlite3_bind_text(st, 1, hash.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); err = "token not found"; return false; }
    long long id = dbColInt(st, 0);
    std::string status = dbColText(st, 1);
    long long expires = dbColInt(st, 2);
    long long revoked = dbColInt(st, 3);
    std::string purpose = dbColText(st, 4);
    variant = dbColText(st, 5);
    std::string ustatus = dbColText(st, 6);
    device_token_id = dbColInt(st, 7);
    sqlite3_finalize(st);

    if (purpose != "install") { err = "not an install token"; return false; }
    if (status != "active" || revoked != 0) { err = "token disabled"; return false; }
    if (expires > 0 && now_ms >= expires) { err = "token expired"; return false; }
    if (ustatus != "active") { err = "account disabled"; return false; }

    sqlite3_stmt* u = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE admin_tokens SET last_used_ms=? WHERE id=?",
                           -1, &u, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(u, 1, now_ms);
        sqlite3_bind_int64(u, 2, id);
        sqlite3_step(u);
        sqlite3_finalize(u);
    }
    token_id = id;
    return true;
}

bool AdminDb::adminTokenDeviceMatches(long long device_token_id, const std::string& hash) {
    if (device_token_id <= 0 || hash.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT 1 FROM admin_tokens WHERE id=? AND purpose='device' AND token_hash=?"
            " AND status='active' AND revoked_ms=0",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, device_token_id);
    sqlite3_bind_text(st, 2, hash.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return ok;
}

// ---------------------------------------------------------------- 设备签到

bool AdminDb::deviceAuth(const std::string& devid, const std::string& dtk,
                         const std::string& fp_json, const std::string& peer_ip,
                         bool allow_anonymous, std::string& err) {
    if (devid.empty()) { err = "bad devid"; return false; }
    std::string fph;
    long long dtk_id = 0;
    long long now = nowMs();
    if (!allow_anonymous) {
        if (!rtutil::isDeviceToken(dtk)) { err = "device token required"; return false; }
        fph = rtfp::hashOfJson(fp_json);
        if (fph.empty()) { err = "device fingerprint required"; return false; }
    }

    std::lock_guard<std::mutex> lk(mu_);

    // 1) 设备令牌：purpose='device'、active、未过期（等级 0 跳过）
    if (!allow_anonymous) {
        {
            sqlite3_stmt* st = nullptr;
            const char* sql =
                "SELECT id,status,expires_at_ms,revoked_ms FROM admin_tokens"
                " WHERE token_hash=? AND purpose='device'";
            if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
                err = "db error";
                return false;
            }
            sqlite3_bind_text(st, 1, rtutil::sha256Hex(dtk).c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) != SQLITE_ROW) {
                sqlite3_finalize(st);
                err = "device token invalid";
                return false;
            }
            dtk_id = dbColInt(st, 0);
            std::string status = dbColText(st, 1);
            long long expires = dbColInt(st, 2);
            long long revoked = dbColInt(st, 3);
            sqlite3_finalize(st);
            if (status != "active" || revoked != 0) { err = "device token disabled"; return false; }
            if (expires > 0 && now >= expires) { err = "device token expired"; return false; }
        }
    }

    // 2) 设备是否被停用（权限页「停用设备」要真的挡住连接）。
    //    没有 res_devices 记录的设备走后续 register 检查，这里不拦。
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT enabled FROM res_devices WHERE devid=?", -1, &st,
                               nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 0) {
                sqlite3_finalize(st);
                err = "device disabled";
                return false;
            }
            sqlite3_finalize(st);
        }
    }
    // 等级 0 只做上面的停用检查，不要求登记与令牌
    if (allow_anonymous) return true;

    // 3) 登记信息：dtk 必须一致，指纹必须一致
    long long cred_dtk = -1;
    long long cred_auth_ms = 0;
    std::string cred_fp, cred_ip;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT dtk_id,fingerprint,last_auth_ms,last_ip FROM device_creds WHERE devid=?",
                -1, &st, nullptr) != SQLITE_OK) {
            err = "db error";
            return false;
        }
        sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            cred_dtk = dbColInt(st, 0);
            cred_fp = dbColText(st, 1);
            cred_auth_ms = dbColInt(st, 2);
            cred_ip = dbColText(st, 3);
        }
        sqlite3_finalize(st);
    }
    if (cred_dtk <= 0) {
        // 没有登记记录：不能用“首次连接”自封，必须先走一键安装/部署的 register
        err = "device not registered";
        return false;
    }
    if (cred_dtk != dtk_id) {
        err = "device bound to another token";
        return false;
    }
    if (cred_fp.empty()) {
        err = "device fingerprint not bound";
        return false;
    }
    if (fph != cred_fp) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "UPDATE device_creds SET fp_mismatch_ms=?,fp_mismatch_count=fp_mismatch_count+1,"
                " last_auth_ms=?,last_ip=? WHERE devid=?",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, now);
            sqlite3_bind_int64(st, 2, now);
            sqlite3_bind_text(st, 3, peer_ip.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, devid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
        err = "device fingerprint mismatch";
        return false;
    }

    // 4) 记录本次签到。
    //    一分钟内、同一来源 IP 的重连不再写：重连风暴时设备会连续重连，
    //    每次都写两行没有信息量，却把 WAL 撑大、把数据面线程拖进磁盘。
    if (now - cred_auth_ms < 60000 && cred_ip == peer_ip) return true;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "UPDATE device_creds SET last_auth_ms=?,last_ip=? WHERE devid=?",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, now);
            sqlite3_bind_text(st, 2, peer_ip.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, devid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
        if (sqlite3_prepare_v2(db_,
                "UPDATE admin_tokens SET last_used_ms=?,last_used_ip=? WHERE id=?",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, now);
            sqlite3_bind_text(st, 2, peer_ip.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, dtk_id);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
    }
    return true;
}

bool AdminDb::deviceInstallRegister(const std::string& devid, long long install_token_id,
                                    const std::string& fp_json, const std::string& arch,
                                    const std::string& hostname, const std::string& fp_source,
                                    std::string& fp_out, std::string& err) {
    if (devid.empty() || devid.size() > 96) { err = "bad devid"; return false; }
    long long dtk_id = 0;
    {
        long long now = nowMs();
        std::lock_guard<std::mutex> lk(mu_);
        sqlite3_stmt* st = nullptr;
        const char* sql =
            "SELECT device_token_id,status,expires_at_ms,revoked_ms FROM admin_tokens"
            " WHERE id=? AND purpose='install'";
        if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
            err = "db error";
            return false;
        }
        sqlite3_bind_int64(st, 1, install_token_id);
        if (sqlite3_step(st) != SQLITE_ROW) {
            sqlite3_finalize(st);
            err = "安装令牌不存在";
            return false;
        }
        dtk_id = dbColInt(st, 0);
        std::string status = dbColText(st, 1);
        long long expires = dbColInt(st, 2);
        long long revoked = dbColInt(st, 3);
        sqlite3_finalize(st);
        if (status != "active" || revoked != 0) { err = "安装令牌已失效"; return false; }
        if (expires > 0 && now >= expires) { err = "安装令牌已过期"; return false; }
        if (dtk_id <= 0) { err = "安装令牌没有绑定设备令牌"; return false; }
    }
    return deviceRegisterWithToken(devid, dtk_id, fp_json, arch, hostname, fp_source, fp_out, err);
}

bool AdminDb::deviceRegisterWithToken(const std::string& devid, long long dtk_id,
                                      const std::string& fp_json, const std::string& arch,
                                      const std::string& hostname, const std::string& fp_source,
                                      std::string& fp_out, std::string& err) {
    if (devid.empty() || devid.size() > 96) { err = "bad devid"; return false; }
    if (dtk_id <= 0) { err = "设备令牌不存在"; return false; }
    std::string fph = rtfp::hashOfJson(fp_json);
    if (fph.empty()) { err = "设备指纹为空：找不到 machine-id / DMI / MAC"; return false; }
    long long now = nowMs();

    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 设备令牌本身可能被停用/删除
    if (sqlite3_prepare_v2(db_,
            "SELECT status,revoked_ms FROM admin_tokens WHERE id=? AND purpose='device'",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "db error";
        return false;
    }
    sqlite3_bind_int64(st, 1, dtk_id);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); err = "设备令牌不存在"; return false; }
    std::string dstatus = dbColText(st, 0);
    long long drevoked = dbColInt(st, 1);
    sqlite3_finalize(st);
    if (dstatus != "active" || drevoked != 0) { err = "设备令牌已被停用，请重新生成安装命令"; return false; }

    // 一个 dtk 只能登记一台设备：否则同一令牌可以克隆到多台机器上冒充
    {
        sqlite3_stmt* st2 = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT devid FROM device_creds WHERE dtk_id=? AND devid<>?",
                               -1, &st2, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st2, 1, dtk_id);
            sqlite3_bind_text(st2, 2, devid.c_str(), -1, SQLITE_TRANSIENT);
            bool taken = sqlite3_step(st2) == SQLITE_ROW;
            sqlite3_finalize(st2);
            if (taken) {
                err = "设备令牌已经绑定到另一台设备，请重新生成安装命令";
                return false;
            }
        }
    }

    const char* upsert =
        "INSERT INTO device_creds(devid,dtk_id,fingerprint,arch,hostname,fp_source,"
        " registered_ms,bound_ms,fp_mismatch_ms,fp_mismatch_count)"
        " VALUES(?,?,?,?,?,?,?,?,0,0)"
        " ON CONFLICT(devid) DO UPDATE SET dtk_id=excluded.dtk_id,"
        " fingerprint=excluded.fingerprint,arch=excluded.arch,hostname=excluded.hostname,"
        " fp_source=excluded.fp_source,registered_ms=excluded.registered_ms,"
        " bound_ms=excluded.bound_ms,fp_mismatch_ms=0,fp_mismatch_count=0";
    if (sqlite3_prepare_v2(db_, upsert, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, dtk_id);
    sqlite3_bind_text(st, 3, fph.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, arch.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, hostname.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, fp_source.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 7, now);
    sqlite3_bind_int64(st, 8, now);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) err = sqlite3_errmsg(db_);
    sqlite3_finalize(st);
    if (!ok) return false;
    fp_out = fph;

    // 先落一条设备记录：刚登记还没连上（或指纹被拒）时，列表里也能看到这台机器
    sqlite3_stmt* rs = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT OR IGNORE INTO res_devices(devid,name,version,online,last_seen_ms,"
            " enabled,source,updated_ms) VALUES(?, '', '', 0, 0, 1, 'agent', ?)",
            -1, &rs, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(rs, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(rs, 2, now);
        sqlite3_step(rs);
        sqlite3_finalize(rs);
    }
    return true;
}

bool AdminDb::deviceDevidsForDtk(long long dtk_id, std::vector<std::string>& out) {
    out.clear();
    if (dtk_id <= 0) return true;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT devid FROM device_creds WHERE dtk_id=?", -1, &st,
                           nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, dtk_id);
    while (sqlite3_step(st) == SQLITE_ROW) out.push_back(dbColText(st, 0));
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::deviceCredGet(const std::string& devid, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT c.dtk_id,c.fingerprint,c.arch,c.hostname,c.fp_source,c.registered_ms,"
            " c.bound_ms,c.last_auth_ms,c.last_ip,c.fp_mismatch_ms,c.fp_mismatch_count,"
            " COALESCE(t.status,'')"
            " FROM device_creds c LEFT JOIN admin_tokens t ON t.id=c.dtk_id WHERE c.devid=?",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_ROW;
    if (ok) {
        json j;
        j["dtk_id"] = dbColInt(st, 0);
        j["fingerprint"] = dbColText(st, 1);
        j["fp_arch"] = dbColText(st, 2);
        j["fp_hostname"] = dbColText(st, 3);
        j["fp_source"] = dbColText(st, 4);
        j["fp_registered_ms"] = dbColInt(st, 5);
        j["fp_bound_ms"] = dbColInt(st, 6);
        j["fp_last_auth_ms"] = dbColInt(st, 7);
        j["fp_last_ip"] = dbColText(st, 8);
        j["fp_mismatch_ms"] = dbColInt(st, 9);
        j["fp_mismatch_count"] = dbColInt(st, 10);
        j["dtk_status"] = dbColText(st, 11);
        json_out = j.dump();
    }
    sqlite3_finalize(st);
    return ok;
}

void AdminDb::adminTokenPurgeExpiredInstall(long long now_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM admin_tokens WHERE purpose='install'"
                                " AND expires_at_ms>0 AND expires_at_ms<?",
                           -1, &st, nullptr) != SQLITE_OK)
        return;
    sqlite3_bind_int64(st, 1, now_ms);
    sqlite3_step(st);
    sqlite3_finalize(st);
}

bool AdminDb::downloadTokenCreate(const std::string& hash, const std::string& file_path,
                                  const std::string& file_name, long long expires_at_ms,
                                  const std::string& created_by, std::string& err) {
    if (hash.empty() || file_path.empty() || file_name.empty()) {
        err = "bad download token";
        return false;
    }
    long long now = nowMs();
    if (expires_at_ms <= now) { err = "download token already expired"; return false; }
    std::lock_guard<std::mutex> lk(mu_);
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    auto rollback = [this]() { sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr); };

    // 同一个人重新点「复制链接」时，之前没用的链接立即作废，避免一页堆出多个有效 URL。
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM deploy_download_tokens WHERE created_by=? AND used_ms=0",
                           -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    sqlite3_bind_text(st, 1, created_by.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);

    const char* sql =
        "INSERT INTO deploy_download_tokens(token_hash,file_path,file_name,expires_at_ms,"
        "used_ms,created_by,created_ms) VALUES(?,?,?,?,0,?,?)";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    sqlite3_bind_text(st, 1, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, file_path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, file_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, expires_at_ms);
    sqlite3_bind_text(st, 5, created_by.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, now);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    if (!ok) err = sqlite3_errmsg(db_);
    sqlite3_finalize(st);
    if (!ok) {
        rollback();
        return false;
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    return true;
}

bool AdminDb::downloadTokenUse(const std::string& hash, long long now_ms, long long expires_at_ms,
                               std::string& file_path, std::string& file_name, std::string& err) {
    if (hash.empty()) { err = "bad token"; return false; }
    std::lock_guard<std::mutex> lk(mu_);
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    auto rollback = [this]() { sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr); };

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,file_path,file_name,expires_at_ms,used_ms FROM deploy_download_tokens"
            " WHERE token_hash=?",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    sqlite3_bind_text(st, 1, hash.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        rollback();
        err = "下载链接无效";
        return false;
    }
    long long id = dbColInt(st, 0);
    file_path = dbColText(st, 1);
    file_name = dbColText(st, 2);
    long long exp = dbColInt(st, 3);
    long long used = dbColInt(st, 4);
    sqlite3_finalize(st);

    if (used != 0) { rollback(); err = "下载链接已使用"; return false; }
    if (exp <= now_ms) { rollback(); err = "下载链接已过期"; return false; }
    if (expires_at_ms > 0 && expires_at_ms != exp) { rollback(); err = "下载链接时效校验失败"; return false; }

    if (sqlite3_prepare_v2(db_,
            "UPDATE deploy_download_tokens SET used_ms=? WHERE id=? AND used_ms=0",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    sqlite3_bind_int64(st, 1, now_ms);
    sqlite3_bind_int64(st, 2, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db_) == 1;
    if (!ok) err = "下载链接已使用";
    sqlite3_finalize(st);
    if (!ok) {
        rollback();
        return false;
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    return true;
}

void AdminDb::downloadTokenPurgeExpired(long long now_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM deploy_download_tokens WHERE expires_at_ms<?",
                           -1, &st, nullptr) != SQLITE_OK)
        return;
    sqlite3_bind_int64(st, 1, now_ms);
    sqlite3_step(st);
    sqlite3_finalize(st);
}

bool AdminDb::adminTokenSpec(long long id, DbTokenSpec& spec, long long& user_id, std::string& username,
                             std::string* status, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT user_id,username,name,expires_at_ms,status FROM admin_tokens WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); err = "token not found"; return false; }
    user_id = dbColInt(st, 0);
    username = dbColText(st, 1);
    spec.name = dbColText(st, 2);
    spec.expires_at_ms = dbColInt(st, 3);
    if (status != nullptr) *status = dbColText(st, 4);
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::adminTokenUpdate(long long id, const DbTokenSpec& spec, const std::string& status,
                               std::string& err) {
    if (spec.name.size() > 64) { err = "名称过长"; return false; }
    if (status != "active" && status != "disabled" && status != "revoked") {
        err = "bad status";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "UPDATE admin_tokens SET name=?,status=?,expires_at_ms=?,"
        "revoked_ms=CASE WHEN ?='revoked' AND revoked_ms=0 THEN ? ELSE revoked_ms END "
        "WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    long long now = nowMs();
    sqlite3_bind_text(st, 1, spec.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, spec.expires_at_ms);
    sqlite3_bind_text(st, 4, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 5, now);
    sqlite3_bind_int64(st, 6, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db_) > 0;
    if (!ok) err = "token not found";
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::adminTokenRotate(long long id, std::string& plain_out, std::string& json_out,
                               std::string& err) {
    plain_out = rtutil::newAdminToken();
    if (plain_out.empty()) { err = "随机数不可用"; return false; }
    std::string hash = rtutil::sha256Hex(plain_out);
    std::string prefix = rtutil::tokenPrefix(plain_out);

    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "UPDATE admin_tokens SET token_hash=?,token_prefix=?,status='active',revoked_ms=0,"
        "last_used_ms=0,last_used_ip='' WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    sqlite3_bind_text(st, 1, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, prefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db_) > 0;
    if (!ok) err = "token not found";
    sqlite3_finalize(st);
    if (!ok) return false;

    sqlite3_stmt* q = nullptr;
    std::string qsql = std::string(kTokenSelect) + " WHERE t.id=?";
    if (sqlite3_prepare_v2(db_, qsql.c_str(), -1, &q, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(q, 1, id);
        if (sqlite3_step(q) == SQLITE_ROW) json_out = tokenJson(q).dump();
        sqlite3_finalize(q);
    }
    return true;
}

bool AdminDb::adminTokenDelete(long long id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE admin_tokens SET status='revoked',revoked_ms=? WHERE id=?",
                           -1, &st, nullptr) != SQLITE_OK) {
        err = "db error";
        return false;
    }
    sqlite3_bind_int64(st, 1, nowMs());
    sqlite3_bind_int64(st, 2, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db_) > 0;
    if (!ok) err = "token not found";
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::adminTokenAuth(const std::string& hash, long long now_ms, const std::string& ip,
                             DbUser& user, long long& token_id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "SELECT t.id,t.status,t.expires_at_ms,t.revoked_ms,t.last_used_ms,"
        "u.id,u.username,u.role,u.status,u.created_ms,t.purpose "
        "FROM admin_tokens t JOIN users u ON u.id=t.user_id WHERE t.token_hash=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
    sqlite3_bind_text(st, 1, hash.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        err = "token not found";
        return false;
    }
    long long id = dbColInt(st, 0);
    std::string tstatus = dbColText(st, 1);
    long long expires = dbColInt(st, 2);
    long long revoked = dbColInt(st, 3);
    long long last_used = dbColInt(st, 4);
    user.id = dbColInt(st, 5);
    user.username = dbColText(st, 6);
    user.role = dbColText(st, 7);
    user.status = dbColText(st, 8);
    user.created_ms = dbColInt(st, 9);
    std::string purpose = dbColText(st, 10);
    sqlite3_finalize(st);

    // 临时安装令牌只能下载安装包，不能当管理 API 凭据用
    if (!purpose.empty()) { err = "token is not an admin token"; return false; }
    if (tstatus != "active" || revoked != 0) { err = "token disabled"; return false; }
    if (expires > 0 && now_ms >= expires) { err = "token expired"; return false; }
    if (user.status != "active") { err = "account disabled"; return false; }

    // 30 秒内的重复请求不再写库，避免每个 API 调用都产生一次 WAL 写入
    if (now_ms - last_used > 30000) {
        sqlite3_stmt* u = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE admin_tokens SET last_used_ms=?,last_used_ip=? WHERE id=?",
                               -1, &u, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(u, 1, now_ms);
            sqlite3_bind_text(u, 2, ip.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(u, 3, id);
            sqlite3_step(u);
            sqlite3_finalize(u);
        }
    }
    token_id = id;
    return true;
}

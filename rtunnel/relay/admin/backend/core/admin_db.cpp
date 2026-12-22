#include "core/admin_db.hpp"
#include "common/sha256.hpp"
#include "cpputil/json.hpp"
#include "common/logging.hpp"

#include "sqlite3.h"

#include "openssl/evp.h"
#include "openssl/rand.h"

#include <atomic>
#include <time.h>
#include <string.h>
#include <stdio.h>

namespace {

std::string hexEncode(const unsigned char* p, size_t n) {
    static const char* h = "0123456789abcdef";
    std::string s;
    s.resize(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s[2 * i] = h[p[i] >> 4];
        s[2 * i + 1] = h[p[i] & 0xF];
    }
    return s;
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool hexDecode(const std::string& s, unsigned char* out, size_t n) {
    if (s.size() != n * 2) return false;
    for (size_t i = 0; i < n; ++i) {
        int a = hexVal(s[2 * i]), b = hexVal(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (unsigned char)((a << 4) | b);
    }
    return true;
}

const int PBKDF2_ITER = 120000;
const int SALT_LEN = 16;
const int KEY_LEN = 32;

void dbProfileCb(void* arg, const char* /*sql*/, sqlite3_uint64 ns) {
    static_cast<AdminDb*>(arg)->recordQuery((unsigned long long)ns);
}

} // namespace

void AdminDb::recordQuery(unsigned long long ns) {
    unsigned long long us = ns / 1000;
    q_total_.fetch_add(1, std::memory_order_relaxed);
    q_us_.fetch_add(us, std::memory_order_relaxed);
    if (us >= 100000) q_slow_.fetch_add(1, std::memory_order_relaxed);
    unsigned long long cur = q_max_us_.load(std::memory_order_relaxed);
    while (us > cur && !q_max_us_.compare_exchange_weak(cur, us, std::memory_order_relaxed)) {}
}

void AdminDb::stats(DbStats& out) const {
    out.queries = q_total_.load(std::memory_order_relaxed);
    out.total_us = q_us_.load(std::memory_order_relaxed);
    out.max_us = q_max_us_.load(std::memory_order_relaxed);
    out.slow_queries = q_slow_.load(std::memory_order_relaxed);
}

namespace {

// 列索引越界时 sqlite3_column_* 只返回 NULL，不报错——
// 「SELECT 少写了一列、读取索引却没改」这类 bug 就是靠这个静默漏过去的
// （distDue 漏掉 phase 那次，表现是每个 tick 都重新下发 OTA）。
// 这里把越界变成一条明确的告警，前 20 次全打，之后静默，避免刷日志。
bool colInRange(sqlite3_stmt* st, int col) {
    if (st == nullptr) return false;
    int n = sqlite3_column_count(st);
    if (col >= 0 && col < n) return true;
    static std::atomic<int> warned{0};
    if (warned.fetch_add(1) < 20) {
        logf_e_("[db] 读取第 %d 列越界（该语句只有 %d 列）：SELECT 与读取索引不一致", col, n);
    }
    return false;
}

}  // namespace

std::string dbColText(sqlite3_stmt* st, int col) {
    if (!colInRange(st, col)) return "";
    const unsigned char* p = sqlite3_column_text(st, col);
    return p ? (const char*)p : "";
}

long long dbColInt(sqlite3_stmt* st, int col) {
    if (!colInRange(st, col)) return 0;
    return sqlite3_column_int64(st, col);
}

bool dbIsDay(const std::string& s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

AdminDb::~AdminDb() {
    if (db_) { sqlite3_close(db_); db_ = nullptr; }
}

long long AdminDb::nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

std::string AdminDb::randomHex(int bytes) {
    std::vector<unsigned char> buf(bytes);
    if (RAND_bytes(buf.data(), bytes) != 1) return "";
    return hexEncode(buf.data(), buf.size());
}

std::string AdminDb::sha256Hex(const std::string& data) {
    return rtutil::sha256Hex(data);
}

std::string AdminDb::hashPassword(const std::string& pass, std::string& err) {
    unsigned char salt[SALT_LEN], key[KEY_LEN];
    if (RAND_bytes(salt, sizeof(salt)) != 1) { err = "rand failed"; return ""; }
    if (PKCS5_PBKDF2_HMAC(pass.data(), (int)pass.size(), salt, sizeof(salt),
                          PBKDF2_ITER, EVP_sha256(), sizeof(key), key) != 1) {
        err = "pbkdf2 failed";
        return "";
    }
    char head[64];
    snprintf(head, sizeof(head), "pbkdf2$%d$", PBKDF2_ITER);
    return std::string(head) + hexEncode(salt, sizeof(salt)) + "$" + hexEncode(key, sizeof(key));
}

bool AdminDb::verifyPassword(const std::string& pass, const std::string& stored) {
    int iter = 0;
    char salt_hex[64] = {0}, key_hex[128] = {0};
    if (sscanf(stored.c_str(), "pbkdf2$%d$%63[0-9a-f]$%127[0-9a-f]", &iter, salt_hex, key_hex) != 3) return false;
    unsigned char salt[SALT_LEN], want[KEY_LEN], got[KEY_LEN];
    if (!hexDecode(salt_hex, salt, sizeof(salt))) return false;
    if (!hexDecode(key_hex, want, sizeof(want))) return false;
    if (PKCS5_PBKDF2_HMAC(pass.data(), (int)pass.size(), salt, sizeof(salt),
                          iter, EVP_sha256(), sizeof(got), got) != 1) return false;
    unsigned char diff = 0;
    for (int i = 0; i < KEY_LEN; ++i) diff |= (unsigned char)(got[i] ^ want[i]);
    return diff == 0;
}

bool AdminDb::exec(const char* sql, std::string& err) {
    char* e = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &e) != SQLITE_OK) {
        err = e ? e : "sqlite error";
        if (e) sqlite3_free(e);
        return false;
    }
    return true;
}

bool AdminDb::open(const std::string& path, std::string& err) {
    path_ = path;
    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
        err = db_ ? sqlite3_errmsg(db_) : "open failed";
        if (db_) { sqlite3_close(db_); db_ = nullptr; }
        return false;
    }
    sqlite3_busy_timeout(db_, 3000);
    // 语句耗时统计：/metrics 的 rtunnel_admin_db_* 由此而来
    sqlite3_profile(db_, dbProfileCb, this);
    std::string e;
    // WAL + NORMAL：每个事务不再等 fsync。设备 AUTH 会在数据面线程里写
    // last_auth/last_ip，默认的 FULL 让每条写都要落盘，重连风暴时直接把
    // relay 的事件循环按在磁盘延迟上（实测上限 ~150 次认证/秒）。
    // NORMAL 下事务对进程崩溃仍然安全，只有掉电可能丢最后几条提交；
    // 这几张表存的是会话/签到元数据，不是业务账，取舍可接受。
    if (!exec("PRAGMA journal_mode=WAL;", e) || !exec("PRAGMA synchronous=NORMAL;", e) ||
        !migrate(e)) {
        err = e;
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    return true;
}


bool AdminDb::getSettings(std::map<std::string, std::string>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT key,value FROM settings", -1, &st, nullptr) != SQLITE_OK) return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        out[(const char*)sqlite3_column_text(st, 0)] = (const char*)sqlite3_column_text(st, 1);
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::setSetting(const std::string& key, const std::string& value, const std::string& by) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "INSERT INTO settings(key,value,updated_ms,updated_by) VALUES(?,?,?,?) "
                      "ON CONFLICT(key) DO UPDATE SET value=excluded.value,"
                      " updated_ms=excluded.updated_ms, updated_by=excluded.updated_by";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, value.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, nowMs());
    sqlite3_bind_text(st, 4, by.c_str(), -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::getUserPrefs(long long uid, std::map<std::string, std::string>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT key,value FROM user_prefs WHERE user_id=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, uid);
    while (sqlite3_step(st) == SQLITE_ROW) {
        out[(const char*)sqlite3_column_text(st, 0)] = (const char*)sqlite3_column_text(st, 1);
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::setUserPref(long long uid, const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "INSERT INTO user_prefs(user_id,key,value) VALUES(?,?,?) "
                      "ON CONFLICT(user_id,key) DO UPDATE SET value=excluded.value";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, uid);
    sqlite3_bind_text(st, 2, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, value.c_str(), -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::initialized() {
    int n = 0;
    return countUsers(n) && n > 0;
}

bool AdminDb::countUsers(int& n) {
    std::lock_guard<std::mutex> lk(mu_);
    n = 0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM users", -1, &st, nullptr) != SQLITE_OK) return false;
    if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return true;
}

static void fillUser(sqlite3_stmt* st, DbUser& u) {
    u.id = sqlite3_column_int64(st, 0);
    u.username = (const char*)sqlite3_column_text(st, 1);
    u.role = (const char*)sqlite3_column_text(st, 2);
    u.status = (const char*)sqlite3_column_text(st, 3);
    u.created_ms = sqlite3_column_int64(st, 4);
}

// 用户名用于日志与审计行：禁止控制字符，允许中间空格，禁止首尾空白，长度 1..64
static bool validUserName(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    if (s.front() == ' ' || s.back() == ' ') return false;
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool AdminDb::createUser(const std::string& user, const std::string& pass,
                         const std::string& role, std::string& err, long long* out_id) {
    if (!validUserName(user)) { err = "用户名不合法（1-64 字符，不含控制字符，首尾不能是空格）"; return false; }
    if (pass.size() < 8) { err = "password < 8 chars"; return false; }
    if (role != "admin" && role != "manager" && role != "operator" && role != "viewer" &&
        role != "developer") {
        err = "bad role";
        return false;
    }
    {
        int n = 0;
        if (!countUsers(n)) { err = "db error"; return false; }
        if (role == "admin" && n > 0) { err = "admin already exists"; return false; }
    }
    std::string hash = hashPassword(pass, err);
    if (hash.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "INSERT INTO users(username,pass_hash,role,status,created_ms)"
                      " VALUES(?,?,?,'active',?)";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = sqlite3_errmsg(db_); return false; }
    sqlite3_bind_text(st, 1, user.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, role.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, nowMs());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) { err = (rc == SQLITE_CONSTRAINT) ? "username exists" : sqlite3_errmsg(db_); return false; }
    long long uid = sqlite3_last_insert_rowid(db_);
    if (out_id) *out_id = uid;
    // 角色只决定初始权限组：新账号直接进入对应的内置组，之后权限只由组求值
    sqlite3_stmt* g = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
            " SELECT id,'user',?,? FROM perm_groups WHERE builtin_key=?", -1, &g, nullptr) == SQLITE_OK) {
        std::string sid = std::to_string(uid);
        sqlite3_bind_text(g, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(g, 2, nowMs());
        sqlite3_bind_text(g, 3, role.c_str(), -1, SQLITE_TRANSIENT);
        int grc = sqlite3_step(g);
        bool joined = grc == SQLITE_DONE && sqlite3_changes(db_) > 0;
        if (!joined) {
            // 角色组缺失时不留半成品账号：没有组的账号登录后什么都做不了
            sqlite3_stmt* del = nullptr;
            if (sqlite3_prepare_v2(db_, "DELETE FROM users WHERE id=?", -1, &del, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(del, 1, uid);
                sqlite3_step(del);
            }
            sqlite3_finalize(del);
            err = "角色权限组不存在";
            return false;
        }
    }
    sqlite3_finalize(g);
    return true;
}

bool AdminDb::findUser(const std::string& name, DbUser& out, std::string* pass_hash) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id,username,role,status,created_ms,pass_hash"
                                " FROM users WHERE username=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_ROW;
    if (ok) {
        fillUser(st, out);
        if (pass_hash) *pass_hash = (const char*)sqlite3_column_text(st, 5);
    }
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::findUserById(long long id, DbUser& out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id,username,role,status,created_ms"
                                " FROM users WHERE id=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, id);
    bool ok = sqlite3_step(st) == SQLITE_ROW;
    if (ok) fillUser(st, out);
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::listUsers(std::vector<DbUser>& out, const std::string& only_role) {
    std::lock_guard<std::mutex> lk(mu_);
    out.clear();
    sqlite3_stmt* st = nullptr;
    const char* sql = only_role.empty()
        ? "SELECT id,username,role,status,created_ms FROM users ORDER BY id"
        : "SELECT id,username,role,status,created_ms FROM users WHERE role=? ORDER BY id";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    if (!only_role.empty()) sqlite3_bind_text(st, 1, only_role.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
        DbUser u; fillUser(st, u); out.push_back(u);
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::setPassword(long long id, const std::string& pass, std::string& err) {
    if (pass.size() < 8) { err = "password < 8 chars"; return false; }
    std::string hash = hashPassword(pass, err);
    if (hash.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE users SET pass_hash=? WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_); return false;
    }
    sqlite3_bind_text(st, 1, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::setStatus(long long id, const std::string& status) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE users SET status=? WHERE id=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::setRole(long long id, const std::string& role) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string e;
    if (!exec("BEGIN", e)) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE users SET role=? WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
        exec("ROLLBACK", e);
        return false;
    }
    sqlite3_bind_text(st, 1, role.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        exec("ROLLBACK", e);
        return false;
    }
    // 换角色 = 换内置组：自定义组保留，角色组替换成新角色的内置组
    std::string sid = std::to_string(id);
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM perm_group_members WHERE subject_type='user' AND subject_id=?"
            " AND group_id IN (SELECT id FROM perm_groups WHERE builtin_key<>'')",
            -1, &st, nullptr) != SQLITE_OK) {
        exec("ROLLBACK", e);
        return false;
    }
    sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        exec("ROLLBACK", e);
        return false;
    }
    if (sqlite3_prepare_v2(db_,
            "INSERT OR IGNORE INTO perm_group_members(group_id,subject_type,subject_id,added_ms)"
            " SELECT id,'user',?,? FROM perm_groups WHERE builtin_key=?", -1, &st, nullptr) != SQLITE_OK) {
        exec("ROLLBACK", e);
        return false;
    }
    sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, nowMs());
    sqlite3_bind_text(st, 3, role.c_str(), -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        exec("ROLLBACK", e);
        return false;
    }
    exec("COMMIT", e);
    return true;
}

bool AdminDb::removeUser(long long id) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM perm_group_members WHERE subject_type='user' AND subject_id=?", -1, &st, nullptr) ==
        SQLITE_OK) {
        std::string sid = std::to_string(id);
        sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(db_, "DELETE FROM users WHERE id=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return false;
    sqlite3_prepare_v2(db_, "DELETE FROM sessions WHERE user_id=?", -1, &st, nullptr);
    sqlite3_bind_int64(st, 1, id);
    sqlite3_step(st);
    sqlite3_finalize(st);

    // 删除账号时一并清理其 API Token 与分组绑定，避免留下可用凭据
    std::vector<long long> tids;
    if (sqlite3_prepare_v2(db_, "SELECT id FROM admin_tokens WHERE user_id=?", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        while (sqlite3_step(st) == SQLITE_ROW) tids.push_back(sqlite3_column_int64(st, 0));
    }
    sqlite3_finalize(st);
    for (long long tid : tids) {
        std::string sid = std::to_string(tid);
        if (sqlite3_prepare_v2(db_, "DELETE FROM perm_group_members WHERE subject_type='atk' AND subject_id=?",
                               -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, sid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db_, "DELETE FROM admin_tokens WHERE user_id=?", -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        sqlite3_step(st);
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::createSession(const std::string& sid_hash, long long user_id, long long expire_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "INSERT OR REPLACE INTO sessions(sid_hash,user_id,expire_ms) VALUES(?,?,?)",
                           -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, sid_hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, user_id);
    sqlite3_bind_int64(st, 3, expire_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::getSession(const std::string& sid_hash, DbUser& out, long long now_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT u.id,u.username,u.role,u.status,u.created_ms"
                      " FROM sessions s JOIN users u ON u.id=s.user_id"
                      " WHERE s.sid_hash=? AND s.expire_ms>? AND u.status='active'";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, sid_hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, now_ms);
    bool ok = sqlite3_step(st) == SQLITE_ROW;
    if (ok) fillUser(st, out);
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::dropSession(const std::string& sid_hash) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM sessions WHERE sid_hash=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, sid_hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::dropUserSessions(long long user_id) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM sessions WHERE user_id=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, user_id);
    sqlite3_step(st);
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::purgeExpiredSessions(long long now_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM sessions WHERE expire_ms <= ?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, now_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::deviceList(std::vector<std::string>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    out.clear();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT devid FROM res_devices ORDER BY devid", -1, &st, nullptr) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW) out.push_back((const char*)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    return true;
}


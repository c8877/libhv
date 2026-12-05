#include "client_store.hpp"

#include <sqlite3.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <cstdio>
#include <ctime>

namespace {

std::string dirName(const std::string& path) {
    size_t p = path.find_last_of('/');
    if (p == std::string::npos) return std::string(".");
    if (p == 0) return std::string("/");
    return path.substr(0, p);
}

bool ensureDir(const std::string& dir, std::string& err) {
    if (dir.empty()) return true;
    struct stat st;
    if (stat(dir.c_str(), &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            err = "配置目录不是目录: " + dir;
            return false;
        }
        chmod(dir.c_str(), 0700);
        return true;
    }
    std::string parent = dirName(dir);
    if (parent != dir && !ensureDir(parent, err)) return false;
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        err = "创建目录失败: " + dir + ": " + strerror(errno);
        return false;
    }
    chmod(dir.c_str(), 0700);
    return true;
}

int intValue(const std::string& s, int def) {
    if (s.empty()) return def;
    char* end = nullptr;
    long v = strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || (end && *end != '\0')) return def;
    return (int)v;
}

} // namespace

std::string clientDefaultDbPath() {
    const char* home = getenv("HOME");
    if (!home || !*home) home = ".";
    return std::string(home) + "/.rtunnel/client.db";
}

ClientStore::~ClientStore() {
    if (db_) sqlite3_close(db_);
}

bool ClientStore::exec(const char* sql, std::string& err) {
    char* msg = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        err = msg ? msg : "sqlite error";
        if (msg) sqlite3_free(msg);
        return false;
    }
    return true;
}

bool ClientStore::open(const std::string& path, std::string& err) {
    path_ = path;
    if (!ensureDir(dirName(path), err)) return false;

    mode_t old = umask(0077);
    int rc = sqlite3_open(path.c_str(), &db_);
    umask(old);
    if (rc != SQLITE_OK) {
        err = std::string("打开配置库失败: ") + (db_ ? sqlite3_errmsg(db_) : "sqlite3_open");
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return false;
    }
    chmod(path.c_str(), 0600);
    sqlite3_busy_timeout(db_, 3000);

    if (!exec("CREATE TABLE IF NOT EXISTS settings("
              "key TEXT PRIMARY KEY,"
              "value TEXT NOT NULL"
              ")", err))
        return false;
    if (!exec("CREATE TABLE IF NOT EXISTS forwards("
              "id INTEGER PRIMARY KEY AUTOINCREMENT,"
              "listen_host TEXT NOT NULL,"
              "listen_port INTEGER NOT NULL,"
              "devid TEXT NOT NULL,"
              "target_port INTEGER NOT NULL"
              ")", err))
        return false;
    if (!exec("CREATE TABLE IF NOT EXISTS devices("
              "devid TEXT PRIMARY KEY,"
              "name TEXT NOT NULL DEFAULT '',"
              "note TEXT NOT NULL DEFAULT '',"
              "last_seen TEXT NOT NULL DEFAULT '',"
              "last_ip TEXT NOT NULL DEFAULT '',"
              "prefs TEXT NOT NULL DEFAULT '{}',"
              "saved_at INTEGER NOT NULL DEFAULT 0"
              ")", err))
        return false;
    return true;
}

bool ClientStore::load(ClientStoredConfig& cfg, std::string& err) {
    if (!db_) {
        err = "配置库未打开";
        return false;
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT key,value FROM settings", -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char* k = (const char*)sqlite3_column_text(st, 0);
        const char* v = (const char*)sqlite3_column_text(st, 1);
        if (!k || !v) continue;
        std::string key = k;
        std::string val = v;
        if (key == "token") cfg.token = val;
        else if (key == "server") cfg.server = val;
        else if (key == "port") cfg.port = intValue(val, cfg.port);
        else if (key == "socks") cfg.socks = val;
        else if (key == "tty") cfg.tty = val;
    }
    sqlite3_finalize(st);

    if (sqlite3_prepare_v2(db_,
            "SELECT listen_host,listen_port,devid,target_port FROM forwards ORDER BY id",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char* host = (const char*)sqlite3_column_text(st, 0);
        const char* devid = (const char*)sqlite3_column_text(st, 2);
        ClientStoredForward f;
        f.host = host ? host : "127.0.0.1";
        f.listen_port = sqlite3_column_int(st, 1);
        f.devid = devid ? devid : "";
        f.target_port = sqlite3_column_int(st, 3);
        if (f.host.empty() || f.devid.empty() || f.listen_port <= 0 || f.target_port <= 0) continue;
        cfg.forwards.push_back(std::move(f));
    }
    sqlite3_finalize(st);
    return true;
}

bool ClientStore::begin(std::string& err) {
    return exec("BEGIN IMMEDIATE", err);
}

void ClientStore::rollback() {
    if (db_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
}

bool ClientStore::set(const std::string& key, const std::string& value, std::string& err) {
    return setMany({{key, value}}, err);
}

bool ClientStore::setMany(const std::vector<std::pair<std::string, std::string>>& items,
                          std::string& err) {
    if (!db_) {
        err = "配置库未打开";
        return false;
    }
    if (!begin(err)) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "INSERT OR REPLACE INTO settings(key,value) VALUES(?,?)",
                           -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    for (const auto& kv : items) {
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
        sqlite3_bind_text(st, 1, kv.first.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, kv.second.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) != SQLITE_DONE) {
            err = sqlite3_errmsg(db_);
            sqlite3_finalize(st);
            rollback();
            return false;
        }
    }
    sqlite3_finalize(st);
    if (!exec("COMMIT", err)) {
        rollback();
        return false;
    }
    return true;
}

bool ClientStore::saveForwards(const std::vector<ClientStoredForward>& forwards, std::string& err) {    if (!db_) {
        err = "配置库未打开";
        return false;
    }
    if (!begin(err)) return false;
    if (!exec("DELETE FROM forwards", err)) {
        rollback();
        return false;
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO forwards(listen_host,listen_port,devid,target_port) VALUES(?,?,?,?)",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        rollback();
        return false;
    }
    for (const auto& f : forwards) {
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
        sqlite3_bind_text(st, 1, f.host.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 2, f.listen_port);
        sqlite3_bind_text(st, 3, f.devid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 4, f.target_port);
        if (sqlite3_step(st) != SQLITE_DONE) {
            err = sqlite3_errmsg(db_);
            sqlite3_finalize(st);
            rollback();
            return false;
        }
    }
    sqlite3_finalize(st);
    if (!exec("COMMIT", err)) {
        rollback();
        return false;
    }
    return true;
}

bool ClientStore::loadDevices(std::vector<ClientStoredDevice>& out, std::string& err) {
    if (!db_) {
        err = "配置库未打开";
        return false;
    }
    out.clear();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT devid,name,note,last_seen,last_ip,prefs,saved_at FROM devices ORDER BY saved_at DESC,devid",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        ClientStoredDevice d;
        auto text = [st](int col) {
            const char* v = (const char*)sqlite3_column_text(st, col);
            return v ? std::string(v) : std::string();
        };
        d.devid = text(0);
        d.name = text(1);
        d.note = text(2);
        d.last_seen = text(3);
        d.last_ip = text(4);
        d.prefs = text(5);
        if (d.prefs.empty()) d.prefs = "{}";
        d.saved_at = sqlite3_column_int64(st, 6);
        if (d.devid.empty()) continue;
        out.push_back(std::move(d));
    }
    sqlite3_finalize(st);
    return true;
}

bool ClientStore::saveDevice(const ClientStoredDevice& d, std::string& err) {
    if (!db_) {
        err = "配置库未打开";
        return false;
    }
    if (d.devid.empty() || d.devid.size() > 127) {
        err = "设备 ID 无效";
        return false;
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO devices(devid,name,note,last_seen,last_ip,prefs,saved_at) VALUES(?,?,?,?,?,?,?)"
            " ON CONFLICT(devid) DO UPDATE SET name=excluded.name,note=excluded.note,"
            " last_seen=excluded.last_seen,last_ip=excluded.last_ip,prefs=excluded.prefs",
            -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, d.devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, d.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, d.note.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, d.last_seen.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, d.last_ip.c_str(), -1, SQLITE_TRANSIENT);
    std::string prefs = d.prefs.empty() ? std::string("{}") : d.prefs;
    sqlite3_bind_text(st, 6, prefs.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 7, d.saved_at > 0 ? d.saved_at : (long long)time(nullptr));
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    return true;
}

bool ClientStore::deleteDevice(const std::string& devid, std::string& err) {
    if (!db_) {
        err = "配置库未打开";
        return false;
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM devices WHERE devid=?", -1, &st, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        err = sqlite3_errmsg(db_);
        return false;
    }
    return true;
}

// 插件条目的显示名称与备注：relay 侧元数据，不写设备。
#include "core/admin_db.hpp"
#include "cpputil/json.hpp"

#include "sqlite3.h"

using nlohmann::json;

bool AdminDb::pluginMetaList(const std::string& devid, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = NULL;
    if (sqlite3_prepare_v2(db_,
        "SELECT scope,item_key,name,note,updated_by,updated_ms FROM plugin_meta"
        " WHERE devid=? ORDER BY scope,item_key", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j;
        j["scope"] = (const char*)sqlite3_column_text(st, 0);
        j["key"] = (const char*)sqlite3_column_text(st, 1);
        j["name"] = (const char*)sqlite3_column_text(st, 2);
        j["note"] = (const char*)sqlite3_column_text(st, 3);
        j["updated_by"] = (const char*)sqlite3_column_text(st, 4);
        j["updated_ms"] = sqlite3_column_int64(st, 5);
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::pluginMetaSet(const std::string& devid, const std::string& scope, const std::string& item_key,
                           const std::string& name, const std::string& note,
                           const std::string& by, long long now_ms, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    err.clear();
    if (name.empty() && note.empty()) {
        sqlite3_stmt* st = NULL;
        if (sqlite3_prepare_v2(db_, "DELETE FROM plugin_meta WHERE devid=? AND scope=? AND item_key=?",
                               -1, &st, NULL) != SQLITE_OK) {
            err = "delete failed";
            return false;
        }
        sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, scope.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, item_key.c_str(), -1, SQLITE_TRANSIENT);
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE) {
            err = "delete failed";
            return false;
        }
        return true;
    }
    sqlite3_stmt* st = NULL;
    const char* sql = "INSERT INTO plugin_meta(devid,scope,item_key,name,note,updated_by,updated_ms)"
                      " VALUES(?,?,?,?,?,?,?)"
                      " ON CONFLICT(devid,scope,item_key) DO UPDATE SET"
                      " name=excluded.name,note=excluded.note,"
                      " updated_by=excluded.updated_by,updated_ms=excluded.updated_ms";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, NULL) != SQLITE_OK) {
        err = "prepare failed";
        return false;
    }
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, scope.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, item_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, note.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, by.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 7, now_ms);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        err = "write failed";
        return false;
    }
    return true;
}

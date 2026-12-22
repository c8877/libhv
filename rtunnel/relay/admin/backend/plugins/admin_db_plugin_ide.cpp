// 插件 IDE 项目 DB 层：草稿项目只存 spec_json，按归属过滤与分页。
#include "core/admin_db.hpp"

#include "cpputil/json.hpp"

#include "sqlite3.h"

#include <cstdlib>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::string colText(sqlite3_stmt* st, int col) {
    const unsigned char* p = sqlite3_column_text(st, col);
    return p ? std::string((const char*)p) : std::string();
}

json rowProject(sqlite3_stmt* st, bool with_spec) {
    json j{{"id", (long long)sqlite3_column_int64(st, 0)},
           {"owner_user_id", (long long)sqlite3_column_int64(st, 1)},
           {"owner_username", colText(st, 2)},
           {"kind", colText(st, 3)},
           {"plugin_id", colText(st, 4)},
           {"project_name", colText(st, 5)},
           {"created_ms", (long long)sqlite3_column_int64(st, 7)},
           {"updated_ms", (long long)sqlite3_column_int64(st, 8)}};
    if (with_spec) {
        json sp = json::parse(colText(st, 6), nullptr, false);
        j["spec"] = sp.is_object() ? sp : json::object();
    }
    return j;
}

} // namespace

bool AdminDb::pluginIdeProjectList(const std::string& q, const std::string& kind,
                                   long long owner_user_id, int page, int page_size,
                                   std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::lock_guard<std::mutex> lk(mu_);
    std::string where = " WHERE 1=1";
    if (owner_user_id > 0) where += " AND owner_user_id=?";
    if (!kind.empty()) where += " AND kind=?";
    if (!q.empty()) where += " AND (project_name LIKE ? OR plugin_id LIKE ?)";
    auto bind = [&](sqlite3_stmt* st) {
        int idx = 1;
        if (owner_user_id > 0) sqlite3_bind_int64(st, idx++, owner_user_id);
        if (!kind.empty()) sqlite3_bind_text(st, idx++, kind.c_str(), -1, SQLITE_TRANSIENT);
        if (!q.empty()) {
            std::string like = "%" + q + "%";
            sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
        }
    };
    long long total = 0;
    sqlite3_stmt* st = nullptr;
    std::string count_sql = "SELECT COUNT(*) FROM plugin_ide_projects" + where;
    if (sqlite3_prepare_v2(db_, count_sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    bind(st);
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    std::string list_sql = "SELECT id,owner_user_id,owner_username,kind,plugin_id,project_name,spec_json,created_ms,updated_ms"
                           " FROM plugin_ide_projects" + where + " ORDER BY updated_ms DESC, id DESC LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, list_sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    bind(st);
    int idx = 1;
    if (owner_user_id > 0) ++idx;
    if (!kind.empty()) ++idx;
    if (!q.empty()) idx += 2;
    sqlite3_bind_int(st, idx, page_size);
    sqlite3_bind_int(st, idx + 1, (page - 1) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) items.push_back(rowProject(st, false));
    sqlite3_finalize(st);
    json out{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size}};
    json_out = out.dump();
    return true;
}

bool AdminDb::pluginIdeProjectGet(long long id, std::string& json_out, bool& found) {
    found = false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,owner_user_id,owner_username,kind,plugin_id,project_name,spec_json,created_ms,updated_ms"
            " FROM plugin_ide_projects WHERE id=?",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool ok = true;
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = true;
        json_out = rowProject(st, true).dump();
    }
    if (found && json_out.empty()) ok = false;
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::pluginIdeProjectCreate(long long owner_user_id, const std::string& owner_username,
                                     const std::string& kind, const std::string& plugin_id,
                                     const std::string& project_name, const std::string& spec_json,
                                     long long& out_id, std::string& err) {
    if (plugin_id.empty() || project_name.empty()) {
        err = "项目名与插件 id 不能为空";
        return false;
    }
    if (project_name.size() > 120 || plugin_id.size() > 64) {
        err = "项目名或插件 id 过长";
        return false;
    }
    if (spec_json.size() > 512 * 1024) {
        err = "规格数据过大（上限 512KB）";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_ide_projects(owner_user_id,owner_username,kind,plugin_id,project_name,"
            "spec_json,created_ms,updated_ms) VALUES(?,?,?,?,?,?,?,?)",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "创建 IDE 项目失败";
        return false;
    }
    long long now = nowMs();
    sqlite3_bind_int64(st, 1, owner_user_id);
    sqlite3_bind_text(st, 2, owner_username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, plugin_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, project_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, spec_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 7, now);
    sqlite3_bind_int64(st, 8, now);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        err = "创建 IDE 项目失败";
        return false;
    }
    out_id = sqlite3_last_insert_rowid(db_);
    return true;
}

bool AdminDb::pluginIdeProjectUpdate(long long id, const std::string& kind,
                                     const std::string& plugin_id, const std::string& project_name,
                                     const std::string& spec_json, std::string& err) {
    if (plugin_id.empty() || project_name.empty()) {
        err = "项目名与插件 id 不能为空";
        return false;
    }
    if (project_name.size() > 120 || plugin_id.size() > 64) {
        err = "项目名或插件 id 过长";
        return false;
    }
    if (spec_json.size() > 512 * 1024) {
        err = "规格数据过大（上限 512KB）";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "UPDATE plugin_ide_projects SET kind=?,plugin_id=?,project_name=?,spec_json=?,updated_ms=? WHERE id=?",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "更新 IDE 项目失败";
        return false;
    }
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, plugin_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, project_name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, spec_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 5, nowMs());
    sqlite3_bind_int64(st, 6, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) {
        err = "更新 IDE 项目失败";
        return false;
    }
    if (n == 0) {
        err = "项目不存在";
        return false;
    }
    return true;
}

bool AdminDb::pluginIdeProjectDelete(long long id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM plugin_ide_projects WHERE id=?", -1, &st, nullptr) !=
        SQLITE_OK) {
        err = "删除 IDE 项目失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) {
        err = "删除 IDE 项目失败";
        return false;
    }
    if (n == 0) {
        err = "项目不存在";
        return false;
    }
    return true;
}

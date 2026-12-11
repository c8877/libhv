// 插件批量部署的任务行（tasks.kind='plugin'）。
//
// 复用统一任务表：payload 里放插件 id/版本/架构/动作，progress 里放阶段与
// relay 侧句柄（push tid 或 sysop rid）。与 file/ota 的区别只在调度器，
// 列表/详情/事件仍走 task_store 那一套。
#include "core/admin_db.hpp"

#include "cpputil/json.hpp"

#include "sqlite3.h"

using nlohmann::json;

bool AdminDb::pluginInsert(const std::string& batch, const std::string& devid,
                           const std::string& plugin, const std::string& version,
                           const std::string& arch, const std::string& action,
                           const std::string& file, long long size, const std::string& sha,
                           const std::string& sub, const std::string& dir, long long deadline_ms,
                           long long* id) {
    std::lock_guard<std::mutex> lk(mu_);
    json payload;
    payload["plugin"] = plugin;
    payload["version"] = version;
    payload["arch"] = arch;
    payload["action"] = action;
    payload["file"] = file;
    payload["size"] = size;
    payload["sha"] = sha;
    payload["sub"] = sub;
    payload["dir"] = dir;
    const char* sql =
        "INSERT INTO tasks(kind,batch_id,target,payload,status,next_run_ms,deadline_ms,actor,created_ms)"
        " VALUES('plugin',?,?,?,'queued',0,?,'',?)";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, batch.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, devid.c_str(), -1, SQLITE_TRANSIENT);
    std::string pj = payload.dump();
    sqlite3_bind_text(st, 3, pj.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, deadline_ms);
    sqlite3_bind_int64(st, 5, nowMs());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return false;
    if (id) *id = sqlite3_last_insert_rowid(db_);
    return true;
}

bool AdminDb::pluginDue(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    const char* sql =
        "SELECT id,batch_id,target,payload,status,error,progress,attempt,max_attempts,deadline_ms,"
        "started_ms,created_ms FROM tasks"
        " WHERE kind='plugin' AND status IN ('queued','running') ORDER BY id";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    json arr = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j;
        j["id"] = sqlite3_column_int64(st, 0);
        j["batch_id"] = dbColText(st, 1);
        j["devid"] = dbColText(st, 2);
        json payload = json::parse(dbColText(st, 3), nullptr, false);
        j["plugin"] = payload.is_object() ? payload.value("plugin", std::string()) : std::string();
        j["version"] = payload.is_object() ? payload.value("version", std::string()) : std::string();
        j["arch"] = payload.is_object() ? payload.value("arch", std::string()) : std::string();
        j["action"] = payload.is_object() ? payload.value("action", std::string()) : std::string();
        j["file"] = payload.is_object() ? payload.value("file", std::string()) : std::string();
        j["size"] = payload.is_object() ? payload.value("size", 0LL) : 0LL;
        j["sha"] = payload.is_object() ? payload.value("sha", std::string()) : std::string();
        j["sub"] = payload.is_object() ? payload.value("sub", std::string()) : std::string();
        j["dir"] = payload.is_object() ? payload.value("dir", std::string()) : std::string();
        j["status"] = dbColText(st, 4);
        j["error"] = dbColText(st, 5);
        json prog = json::parse(dbColText(st, 6), nullptr, false);
        j["phase"] = prog.is_object() ? prog.value("phase", std::string()) : std::string();
        j["relay_tid"] = prog.is_object() ? prog.value("relay_tid", 0LL) : 0LL;
        j["pct"] = prog.is_object() ? prog.value("pct", -1) : -1;
        j["attempt"] = sqlite3_column_int(st, 7);
        j["max_attempts"] = sqlite3_column_int(st, 8);
        j["deadline_ms"] = sqlite3_column_int64(st, 9);
        j["started_ms"] = sqlite3_column_int64(st, 10);
        j["created_ms"] = sqlite3_column_int64(st, 11);
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::pluginSetPhase(long long id, const std::string& status, const std::string& phase,
                             long long relay_tid, const std::string& error, long long started_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    const char* sql =
        "UPDATE tasks SET status=?, error=?,"
        " progress=json_set(progress,'$.phase',?,'$.relay_tid',?),"
        " started_ms=CASE WHEN ?>0 THEN ? ELSE started_ms END WHERE id=?";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, error.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, phase.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, relay_tid);
    sqlite3_bind_int64(st, 5, started_ms);
    sqlite3_bind_int64(st, 6, started_ms);
    sqlite3_bind_int64(st, 7, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::pluginSetPct(long long id, int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    std::lock_guard<std::mutex> lk(mu_);
    const char* sql = "UPDATE tasks SET progress=json_set(progress,'$.pct',?) WHERE id=?";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int(st, 1, pct);
    sqlite3_bind_int64(st, 2, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::pluginFinish(long long id, const std::string& status, const std::string& error,
                           long long finished_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    const char* sql = "UPDATE tasks SET status=?, error=?, finished_ms=?,"
                      " progress=json_remove(progress,'$.phase') WHERE id=?";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, error.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, finished_ms);
    sqlite3_bind_int64(st, 4, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

namespace {
// 与 dist 的过滤保持一致：受限账号只返回自己可见的设备。参数按位置绑定，
// 调用方已经把 where 拼好。
void appendDevidFilter(std::string& where, std::vector<std::string>& args,
                       const std::vector<std::string>& devids) {
    if (devids.empty()) return;
    where += " AND target IN (";
    for (size_t i = 0; i < devids.size(); ++i) where += (i ? ",?" : "?");
    where += ")";
    for (auto& d : devids) args.push_back(d);
}
} // namespace

bool AdminDb::pluginJobs(const std::string& batch, const std::vector<std::string>& devids,
                         std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string where = " WHERE kind='plugin'";
    std::vector<std::string> args;
    if (!batch.empty()) {
        where += " AND batch_id=?";
        args.push_back(batch);
    }
    appendDevidFilter(where, args, devids);
    std::string sql =
        "SELECT id,batch_id,target,payload,status,error,progress,started_ms,created_ms,finished_ms"
        " FROM tasks" + where + " ORDER BY id DESC LIMIT 200";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    for (size_t i = 0; i < args.size(); ++i)
        sqlite3_bind_text(st, (int)i + 1, args[i].c_str(), -1, SQLITE_TRANSIENT);
    json items = json::array();
    json summary = json::object();
    while (sqlite3_step(st) == SQLITE_ROW) {
        json j;
        j["id"] = sqlite3_column_int64(st, 0);
        j["batch_id"] = dbColText(st, 1);
        j["devid"] = dbColText(st, 2);
        json payload = json::parse(dbColText(st, 3), nullptr, false);
        j["plugin"] = payload.is_object() ? payload.value("plugin", std::string()) : std::string();
        j["version"] = payload.is_object() ? payload.value("version", std::string()) : std::string();
        j["arch"] = payload.is_object() ? payload.value("arch", std::string()) : std::string();
        j["action"] = payload.is_object() ? payload.value("action", std::string()) : std::string();
        j["status"] = dbColText(st, 4);
        j["error"] = dbColText(st, 5);
        json prog = json::parse(dbColText(st, 6), nullptr, false);
        j["phase"] = prog.is_object() ? prog.value("phase", std::string()) : std::string();
        // 只有推送阶段有百分比；没有时给 -1，前端按不确定进度显示
        j["pct"] = prog.is_object() ? prog.value("pct", -1) : -1;
        j["started_ms"] = sqlite3_column_int64(st, 7);
        j["created_ms"] = sqlite3_column_int64(st, 8);
        j["finished_ms"] = sqlite3_column_int64(st, 9);
        std::string stt = j["status"].get<std::string>();
        summary[stt] = summary.value(stt, 0) + 1;
        items.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = json{{"items", items}, {"summary", summary}}.dump();
    return true;
}

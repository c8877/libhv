// 分发任务与文件哈希元数据
#include "core/admin_db.hpp"
#include "cpputil/json.hpp"

#include "sqlite3.h"

#include <string>

using nlohmann::json;

static void fillDistRow(sqlite3_stmt* st, nlohmann::json& j) {
    j["id"] = sqlite3_column_int64(st, 0);
    j["batch_id"] = dbColText(st, 1);
    j["devid"] = dbColText(st, 2);
    j["file_name"] = dbColText(st, 3);
    j["file_size"] = sqlite3_column_int64(st, 4);
    j["sub_dir"] = dbColText(st, 5);
    j["target_path"] = dbColText(st, 6);
    j["status"] = dbColText(st, 7);
    j["start_at_ms"] = sqlite3_column_int64(st, 8);
    j["deadline_at_ms"] = sqlite3_column_int64(st, 9);
    j["retry_count"] = sqlite3_column_int(st, 10);
    j["max_retries"] = sqlite3_column_int(st, 11);
    j["next_retry_ms"] = sqlite3_column_int64(st, 12);
    j["extend_count"] = sqlite3_column_int(st, 13);
    j["sent"] = sqlite3_column_int64(st, 14);
    j["error"] = dbColText(st, 15);
    j["relay_tid"] = sqlite3_column_int64(st, 16);
    j["actor"] = dbColText(st, 17);
    j["created_ms"] = sqlite3_column_int64(st, 18);
    j["started_ms"] = sqlite3_column_int64(st, 19);
    j["finished_ms"] = sqlite3_column_int64(st, 20);
    j["file_sha"] = dbColText(st, 21);
    j["kind"] = dbColText(st, 22);
    j["target_version"] = dbColText(st, 23);
    // OTA 阶段：空 = 传输中，之后 verifying/installing/confirming
    j["phase"] = dbColText(st, 24);
}

bool AdminDb::distInsert(const std::string& batch, const std::string& devid, const std::string& file,
                         long long size, const std::string& sha, const std::string& sub,
                         const std::string& target, const std::string& status,
                         long long start_ms, long long deadline_ms, int max_retries,
                         const std::string& actor, const std::string& kind,
                         const std::string& version, long long* id) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 逐 kind 的差异都在 payload 里（见 rtunnel/docs/design/tasks.md §3）
    json payload;
    payload["file"] = file;
    payload["size"] = size;
    payload["sha"] = sha;
    payload["sub"] = sub;
    payload["dir"] = target;
    payload["version"] = version;
    const char* sql = "INSERT INTO tasks(kind,batch_id,target,payload,status,next_run_ms,"
        "deadline_ms,max_attempts,actor,created_ms) VALUES(?,?,?,?,?,?,?,?,?,?)";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, batch.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, devid.c_str(), -1, SQLITE_TRANSIENT);
    std::string pj = payload.dump();
    sqlite3_bind_text(st, 4, pj.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, start_ms);
    sqlite3_bind_int64(st, 7, deadline_ms);
    sqlite3_bind_int(st, 8, max_retries);
    sqlite3_bind_text(st, 9, actor.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 10, nowMs());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return false;
    if (id) *id = sqlite3_last_insert_rowid(db_);
    return true;
}

bool AdminDb::distUpdate(long long id, const std::string& status, const std::string& error,
                         long long sent, long long relay_tid, long long finished_ms,
                         long long next_retry_ms, int retry_count) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // 回到排队/传输状态时必须清掉上一轮的 phase：重试会重新走传输，
    // 留着 installing 会让调度器拿传输 tid 去查 apply，误判成「relay lost ota apply」。
    bool fresh = (status == "queued" || status == "running" || status == "scheduled");
    const char* sql = fresh
        ? "UPDATE tasks SET status=?, error=?,"
          " progress=json_set(json_remove(progress,'$.phase'),'$.sent',?,'$.relay_tid',?),"
          " finished_ms=?, next_run_ms=?, attempt=? WHERE id=?"
        : "UPDATE tasks SET status=?, error=?,"
          " progress=json_set(progress,'$.sent',?,'$.relay_tid',?),"
          " finished_ms=?, next_run_ms=?, attempt=? WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, error.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, sent);
    sqlite3_bind_int64(st, 4, relay_tid);
    sqlite3_bind_int64(st, 5, finished_ms);
    sqlite3_bind_int64(st, 6, next_retry_ms);
    sqlite3_bind_int(st, 7, retry_count);
    sqlite3_bind_int64(st, 8, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::distProgress(long long id, long long sent) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "UPDATE tasks SET progress=json_set(progress,'$.sent',?) WHERE id=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, sent);
    sqlite3_bind_int64(st, 2, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::distExtend(long long id, long long deadline_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "UPDATE tasks SET status='queued', deadline_ms=?,"
        " progress=json_set(progress,'$.extend',COALESCE(json_extract(progress,'$.extend'),0)+1),"
        " next_run_ms=0 WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, deadline_ms);
    sqlite3_bind_int64(st, 2, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::distGet(long long id, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT id,batch_id,devid,file_name,file_size,sub_dir,target_path,status,"
        "start_at_ms,deadline_at_ms,retry_count,max_retries,next_retry_ms,extend_count,sent,error,"
        // 与 fillDistRow 的索引对齐：少了 phase，详情接口的 phase 恒为空，
        // 任务详情页就看不到「版本校验 / 安装中 / 等待重启」。
        "relay_tid,actor,created_ms,started_ms,finished_ms,file_sha,kind,target_version,"
        "json_extract(progress,'$.phase')"
        " FROM tasks WHERE id=? AND kind IN ('file','ota')";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, id);
    bool ok = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        nlohmann::json j;
        fillDistRow(st, j);
        json_out = j.dump();
        ok = true;
    }
    sqlite3_finalize(st);
    return ok;
}

static void appendDevidFilter(std::string& where, std::vector<std::string>& args,
                              const std::vector<std::string>& devids) {
    if (devids.empty()) return;
    where += " AND devid IN (";
    for (size_t i = 0; i < devids.size(); ++i) {
        if (i) where += ",";
        where += "?";
    }
    where += ")";
    args.insert(args.end(), devids.begin(), devids.end());
}

bool AdminDb::distList(const std::string& status, const std::string& q, const std::string& batch,
                       const std::string& kind, const std::vector<std::string>& devids,
                       const std::string& sort, int dir,
                       int page, int per_page, std::string& json_out, int& total) {
    std::lock_guard<std::mutex> lk(mu_);
    // 同表里还有中继逐设备行与部署作业，各自由自己的页面展示
    std::string where = " WHERE kind IN ('file','ota')";
    std::vector<std::string> args;
    if (!kind.empty()) {
        where += " AND kind=?";
        args.push_back(kind);
    }
    if (status == "active") {
        where += " AND status IN ('scheduled','queued','running','verifying','installing','confirming')";
    } else if (status == "done") {
        where += " AND status='success'";
    } else if (status == "failed_group") {
        where += " AND status IN ('failed','timeout','unsupported')";
    } else if (!status.empty()) {
        where += " AND status=?";
        args.push_back(status);
    }
    if (!batch.empty()) {
        where += " AND batch_id=?";
        args.push_back(batch);
    }
    if (!q.empty()) {
        where += " AND (devid LIKE ? OR file_name LIKE ?)";
        args.push_back("%" + q + "%");
        args.push_back("%" + q + "%");
    }
    appendDevidFilter(where, args, devids);
    std::string countSql = "SELECT COUNT(*) FROM tasks"+where;
    sqlite3_stmt* st = nullptr;
    total = 0;
    if (sqlite3_prepare_v2(db_, countSql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    for (size_t i = 0; i < args.size(); ++i)
        sqlite3_bind_text(st, (int)i + 1, args[i].c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);

    // 排序键白名单，直接拼列名，不接受任意输入
    std::string order;
    if (sort == "id") order = "id";
    else if (sort == "file_name") order = "file_name";
    else if (sort == "kind") order = "kind";
    else if (sort == "devid") order = "devid";
    else if (sort == "target_path") order = "target_path";
    else if (sort == "file_size") order = "file_size";
    else if (sort == "sent") order = "sent";
    else if (sort == "status") order = "status";
    else if (sort == "retry_count") order = "retry_count";
    else if (sort == "deadline_at_ms") order = "deadline_at_ms";
    else if (sort == "target_version") order = "target_version";
    else if (sort == "created_ms") order = "created_ms";
    else if (sort == "time") order = "CASE WHEN finished_ms>0 THEN finished_ms ELSE created_ms END";
    if (order.empty()) {
        order = "id DESC";
    } else {
        order += dir > 0 ? " ASC" : " DESC";
        if (sort != "id") order += ", id DESC";
    }

    std::string sql = "SELECT id,batch_id,devid,file_name,file_size,sub_dir,target_path,status,"
        "start_at_ms,deadline_at_ms,retry_count,max_retries,next_retry_ms,extend_count,sent,error,"
        "relay_tid,actor,created_ms,started_ms,finished_ms,file_sha,kind,target_version,"
        "json_extract(progress,'$.phase') FROM tasks"+where +
        " ORDER BY " + order + " LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = 1;
    for (size_t i = 0; i < args.size(); ++i)
        sqlite3_bind_text(st, idx++, args[i].c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, idx++, per_page);
    sqlite3_bind_int(st, idx++, (page - 1) * per_page);
    nlohmann::json arr = nlohmann::json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        nlohmann::json j;
        fillDistRow(st, j);
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::distDue(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT id,batch_id,devid,file_name,file_size,sub_dir,target_path,status,"
        "start_at_ms,deadline_at_ms,retry_count,max_retries,next_retry_ms,extend_count,sent,error,"
        "relay_tid,actor,created_ms,started_ms,finished_ms,file_sha,kind,target_version,"
        // 必须与 fillDistRow 的索引对齐：少了这一列，phase 恒为空，
        // 每个 tick 都会当成「传输刚完成」重新 startOtaApply。
        "json_extract(progress,'$.phase') FROM tasks"
        " WHERE kind IN ('file','ota') AND status IN ('scheduled','queued','running') ORDER BY id";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    nlohmann::json arr = nlohmann::json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        nlohmann::json j;
        fillDistRow(st, j);
        arr.push_back(j);
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::distSummary(const std::vector<std::string>& devids, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    std::string where = " WHERE kind IN ('file','ota')";
    std::vector<std::string> args;
    appendDevidFilter(where, args, devids);
    std::string sql = "SELECT status,COUNT(*) FROM tasks"+where + " GROUP BY status";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    for (size_t i = 0; i < args.size(); ++i)
        sqlite3_bind_text(st, (int)i + 1, args[i].c_str(), -1, SQLITE_TRANSIENT);
    long long all = 0, active = 0, done = 0, failed = 0, conflict = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        std::string s = (const char*)sqlite3_column_text(st, 0);
        long long n = sqlite3_column_int64(st, 1);
        all += n;
        if (s == "success") done += n;
        else if (s == "failed" || s == "timeout" || s == "unsupported") failed += n;
        else if (s == "conflict") conflict += n;
        else if (s == "canceled") { /* 归入全部，不计进行中 */ }
        else active += n;
    }
    sqlite3_finalize(st);
    nlohmann::json j;
    j["all"] = all;
    j["active"] = active;
    j["done"] = done;
    j["failed"] = failed;
    j["conflict"] = conflict;
    json_out = j.dump();
    return true;
}

bool AdminDb::fileMetaGet(const std::string& name, long long size, long long mtime_ms,
                          std::string& sha) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT size,mtime_ms,sha256 FROM file_meta WHERE name=?",
                           -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = false;
    if (sqlite3_step(st) == SQLITE_ROW &&
        sqlite3_column_int64(st, 0) == size && sqlite3_column_int64(st, 1) == mtime_ms) {
        sha = (const char*)sqlite3_column_text(st, 2);
        ok = !sha.empty();
    }
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::fileMetaPut(const std::string& name, long long size, long long mtime_ms,
                          const std::string& sha) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "INSERT INTO file_meta(name,size,mtime_ms,sha256) VALUES(?,?,?,?) "
                      "ON CONFLICT(name) DO UPDATE SET size=excluded.size,"
                      " mtime_ms=excluded.mtime_ms, sha256=excluded.sha256";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, size);
    sqlite3_bind_int64(st, 3, mtime_ms);
    sqlite3_bind_text(st, 4, sha.c_str(), -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::distAlreadyPushed(const std::string& devid, const std::string& sha) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT 1 FROM tasks WHERE target=? AND file_sha=?"
                      " AND status IN ('success','conflict') LIMIT 1";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, sha.c_str(), -1, SQLITE_TRANSIENT);
    bool found = (sqlite3_step(st) == SQLITE_ROW);
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::distSetPhase(long long id, const std::string& phase, const std::string& error,
                           long long sent, long long relay_tid, long long started_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    // OTA 的阶段不再占用 status：status 始终 running，阶段进 progress.phase，
    // 列表页按 phase 显示「版本校验 / 安装中 / 等待重启」。
    // relay_tid 是 tasks 表的生成列（json_extract(progress,'$.relay_tid')），
    // 只能写 progress，直接 UPDATE 生成列会让整条语句失败。
    const char* sql = "UPDATE tasks SET status='running', error=?,"
        " progress=json_set(progress,'$.phase',?,'$.sent',?,'$.relay_tid',?), started_ms=? WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, error.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, phase.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, sent);
    sqlite3_bind_int64(st, 4, relay_tid);
    sqlite3_bind_int64(st, 5, started_ms);
    sqlite3_bind_int64(st, 6, id);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::distOtaActive(const std::string& devid) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT 1 FROM tasks WHERE target=? AND kind='ota'"
        " AND status IN ('scheduled','queued','running') LIMIT 1";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    bool found = (sqlite3_step(st) == SQLITE_ROW);
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::distOtaLatest(const std::string& devid, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT id,batch_id,devid,file_name,file_size,sub_dir,target_path,status,"
        "start_at_ms,deadline_at_ms,retry_count,max_retries,next_retry_ms,extend_count,sent,error,"
        "relay_tid,actor,created_ms,started_ms,finished_ms,file_sha,kind,target_version,"
        "json_extract(progress,'$.phase')"
        " FROM tasks WHERE target=? AND kind='ota' ORDER BY id DESC LIMIT 1";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        nlohmann::json j;
        fillDistRow(st, j);
        json_out = j.dump();
        ok = true;
    }
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::distOtaSucceeded(const std::string& devid, const std::string& version) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT 1 FROM tasks WHERE target=? AND kind='ota'"
        " AND target_version=? AND status='success' LIMIT 1";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, version.c_str(), -1, SQLITE_TRANSIENT);
    bool found = (sqlite3_step(st) == SQLITE_ROW);
    sqlite3_finalize(st);
    return found;
}

bool AdminDb::distRecover() {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "UPDATE tasks SET status='queued',"
        " progress=json_set(progress,'$.relay_tid',0,'$.phase',''), next_run_ms=0,"
        " error=CASE WHEN kind='relay' THEN 'relay sync restarted' ELSE 'relay restarted' END"
        " WHERE status='running' AND COALESCE(json_extract(progress,'$.phase'),'')"
        "     IN ('','verifying','installing')";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

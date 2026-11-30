// 旧任务表 -> 统一任务表的迁移。
//
// 三张表（distribution_tasks / relay_sync_task / deploy_jobs）在早期版本各写各的，
// 现在统一进 tasks / task_batches / task_events。迁移只跑一次：先复制、校验行数，
// 再在同一个事务里删除旧表；中途失败整体回滚，下次启动重试。
#include "core/admin_db.hpp"

#include "sqlite3.h"

#include <cstring>
#include <string>

namespace {

bool tableExists(sqlite3* db, const char* name) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", -1, &st,
                           nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    bool found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return found;
}

bool hasColumn(sqlite3* db, const char* table, const char* col) {
    std::string sql = std::string("PRAGMA table_info(") + table + ")";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    bool found = false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char* n = (const char*)sqlite3_column_text(st, 1);
        if (n && strcmp(n, col) == 0) { found = true; break; }
    }
    sqlite3_finalize(st);
    return found;
}

long long countRows(sqlite3* db, const char* table) {
    std::string sql = std::string("SELECT COUNT(*) FROM ") + table;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return -1;
    long long n = -1;
    if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return n;
}

}  // namespace

bool AdminDb::taskMigrateLegacy(std::string& err) {
    bool has_dist = tableExists(db_, "distribution_tasks");
    bool has_sync = tableExists(db_, "relay_sync_task");
    bool has_jobs = tableExists(db_, "deploy_jobs");
    if (!has_dist && !has_sync && !has_jobs) return true;

    // 老库可能缺后加的列：先补齐，迁移 SQL 才能统一写
    if (has_dist) {
        if (!hasColumn(db_, "distribution_tasks", "kind")) {
            if (!exec("ALTER TABLE distribution_tasks ADD COLUMN kind TEXT NOT NULL DEFAULT 'file'", err))
                return false;
        }
        if (!hasColumn(db_, "distribution_tasks", "target_version")) {
            if (!exec("ALTER TABLE distribution_tasks ADD COLUMN target_version TEXT NOT NULL DEFAULT ''", err))
                return false;
        }
        if (!hasColumn(db_, "distribution_tasks", "payload_rev")) {
            if (!exec("ALTER TABLE distribution_tasks ADD COLUMN payload_rev INTEGER NOT NULL DEFAULT 0", err))
                return false;
        }
        if (!hasColumn(db_, "distribution_tasks", "wave")) {
            if (!exec("ALTER TABLE distribution_tasks ADD COLUMN wave INTEGER NOT NULL DEFAULT 0", err))
                return false;
        }
    }
    if (has_jobs) {
        if (!hasColumn(db_, "deploy_jobs", "arch")) {
            if (!exec("ALTER TABLE deploy_jobs ADD COLUMN arch TEXT NOT NULL DEFAULT ''", err)) return false;
        }
        if (!hasColumn(db_, "deploy_jobs", "variant")) {
            if (!exec("ALTER TABLE deploy_jobs ADD COLUMN variant TEXT NOT NULL DEFAULT ''", err)) return false;
        }
    }

    if (!exec("BEGIN IMMEDIATE", err)) return false;
    auto abort = [&](const std::string& why) {
        std::string ignored;
        exec("ROLLBACK", ignored);
        err = why;
        return false;
    };

    if (has_dist) {
        long long before = countRows(db_, "distribution_tasks");
        const char* copy =
            "INSERT INTO tasks(kind,batch_id,target,payload,progress,status,attempt,max_attempts,"
            "next_run_ms,deadline_ms,error,actor,created_ms,started_ms,finished_ms)"
            " SELECT kind,batch_id,devid,"
            "  json_object('file',file_name,'size',file_size,'sha',file_sha,'sub',sub_dir,"
            "              'dir',target_path,'version',target_version,'rev',payload_rev,'wave',wave),"
            "  json_object('sent',sent,'relay_tid',relay_tid,'extend',extend_count),"
            "  CASE WHEN status='cancelled' THEN 'canceled' ELSE status END,"
            "  retry_count,max_retries,"
            "  CASE WHEN next_retry_ms>0 THEN next_retry_ms ELSE start_at_ms END,"
            "  deadline_at_ms,error,actor,created_ms,started_ms,finished_ms"
            " FROM distribution_tasks";
        if (!exec(copy, err)) return abort("迁移分发任务失败: " + err);
        long long after = countRows(db_, "tasks");
        if (before != after) return abort("分发任务行数不一致");
        if (!exec("DROP TABLE distribution_tasks", err)) return abort("删除旧分发任务表失败: " + err);
    }

    if (has_sync) {
        long long before = countRows(db_, "relay_sync_task");
        const char* copy =
            "INSERT INTO task_batches(id,kind,name,payload,status,wave_size,wave_interval_s,"
            "fail_threshold_pct,current_wave,total_waves,deadline_ms,wave_done_ms,max_attempts,"
            "actor,created_ms,started_ms,finished_ms)"
            " SELECT batch_id,'relay',name,"
            "  json_object('list',list_json,'rev',list_rev,'allow_leave',allow_leave,'mode',mode),"
            "  status,wave_size,wave_interval_s,fail_threshold_pct,current_wave,total_waves,"
            "  deadline_at_ms,wave_done_ms,max_retries,actor,created_ms,start_at_ms,finished_ms"
            " FROM relay_sync_task";
        if (!exec(copy, err)) return abort("迁移中继同步任务失败: " + err);
        long long after = countRows(db_, "task_batches");
        if (before != after) return abort("中继同步任务行数不一致");
        if (!exec("DROP TABLE relay_sync_task", err)) return abort("删除旧中继任务表失败: " + err);
    }

    if (has_jobs) {
        long long before = countRows(db_, "deploy_jobs");
        long long task_before = countRows(db_, "tasks");
        const char* copy =
            "INSERT INTO tasks(kind,batch_id,target,payload,progress,status,attempt,max_attempts,"
            "next_run_ms,deadline_ms,error,actor,created_ms,started_ms,finished_ms)"
            " SELECT 'deploy','',host,"
            "  json_object('host_id',host_id,'user',username,'component',component,'version',version,"
            "              'arch',arch,'variant',variant,'pkg',pkg,'prefix',prefix,'options',options),"
            "  json_object('step',step),"
            "  status,0,3,0,0,error,actor,created_ms,started_ms,finished_ms"
            " FROM deploy_jobs";
        if (!exec(copy, err)) return abort("迁移部署作业失败: " + err);
        long long after = countRows(db_, "tasks");
        if (after - task_before != before) return abort("部署作业行数不一致");
        // 旧作业的 log 是一整段文本，迁成一条事件；详情页按事件顺序拼回去
        if (!exec("INSERT INTO task_events(task_id,ts_ms,level,step,message)"
                  " SELECT t.id, t.finished_ms, 'info', '', j.log FROM deploy_jobs j"
                  " JOIN tasks t ON t.kind='deploy' AND t.target=j.host"
                  " AND t.created_ms=j.created_ms AND j.log<>''",
                  err))
            return abort("迁移部署日志失败: " + err);
        if (!exec("DROP TABLE deploy_jobs", err)) return abort("删除旧部署作业表失败: " + err);
    }

    if (!exec("INSERT OR REPLACE INTO settings(key,value,updated_ms,updated_by)"
              " VALUES('task_migrated','1',CAST(strftime('%s','now') AS INTEGER)*1000,'migrate')",
              err))
        return abort("写迁移标记失败: " + err);
    if (!exec("COMMIT", err)) return abort("提交迁移失败: " + err);
    return true;
}

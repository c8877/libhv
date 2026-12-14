// 统一任务视图：跨 kind 的列表、详情与事件。
//
// 逐 kind 的写入仍由各自的适配函数（distXxx / relayTaskXxx / deployJobXxx）负责，
// 这里只做「一张表里怎么读」，给 /api/v1/tasks 与任务页用。
#include "core/admin_db.hpp"
#include "core/db_stmt.hpp"

#include "cpputil/json.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

// 任务状态分组：active 含进行中的行；done/failed_group 是对外的筛选口径
void appendStatusFilter(std::string& where, std::vector<std::string>& args, const std::string& status) {
    if (status == "active") {
        // 行级进行中：分发/OTA 只有 scheduled/queued/running；中继还有 pending（待上线）、
        // waiting（等下一波）。阶段（verifying 等）已挪到 progress.phase，不再是状态。
        where += " AND status IN ('scheduled','queued','running','pending','waiting')";
    } else if (status == "done") {
        where += " AND status='success'";
    } else if (status == "failed_group") {
        where += " AND status IN ('failed','timeout','unsupported','conflict')";
    } else if (!status.empty()) {
        where += " AND status=?";
        args.push_back(status);
    }
}

json taskRow(sqlite3_stmt* st) {
    json j;
    j["id"] = (long long)sqlite3_column_int64(st, 0);
    j["kind"] = dbColText(st, 1);
    j["batch_id"] = dbColText(st, 2);
    j["target"] = dbColText(st, 3);
    // 兼容：旧页面/脚本读 devid，统一任务表里字段叫 target。
    // 删除条件：前端与脚本全部改用 target（grep 'taskRow' 的消费方）之后删。
    j["status"] = dbColText(st, 4);
    j["attempt"] = (int)sqlite3_column_int(st, 5);
    j["max_attempts"] = (int)sqlite3_column_int(st, 6);
    j["next_run_ms"] = (long long)sqlite3_column_int64(st, 7);
    j["deadline_ms"] = (long long)sqlite3_column_int64(st, 8);
    j["error"] = dbColText(st, 9);
    j["actor"] = dbColText(st, 10);
    j["created_ms"] = (long long)sqlite3_column_int64(st, 11);
    j["started_ms"] = (long long)sqlite3_column_int64(st, 12);
    j["finished_ms"] = (long long)sqlite3_column_int64(st, 13);
    json payload = json::parse(dbColText(st, 14), nullptr, false);
    if (payload.is_discarded() || !payload.is_object()) payload = json::object();
    j["payload"] = payload;
    j["progress"] = json::parse(dbColText(st, 15), nullptr, false);
    if (j["progress"].is_discarded()) j["progress"] = json::object();
    // OTA 阶段摊平到行上，表格不必自己解 progress
    j["phase"] = j["progress"].value("phase", std::string());
    // 常用字段摊平：老的表格/脚本按 file_name/file_size 读，不必自己解 payload
    j["file_name"] = payload.value("file", std::string());
    j["file_size"] = (long long)payload.value("size", (long long)0);
    return j;
}

const char* kTaskCols =
    "id,kind,batch_id,target,status,attempt,max_attempts,next_run_ms,deadline_ms,error,actor,"
    "created_ms,started_ms,finished_ms,payload,progress";

// 列表与汇总共用的过滤条件：kind 白名单 + 状态分组 + 关键词 + 设备范围
void buildTaskFilter(std::string& where, std::vector<std::string>& args,
                     const std::vector<std::string>& kinds, const std::string& status,
                     const std::string& q, const std::vector<std::string>& devids, bool dev_scoped) {
    if (kinds.empty()) {
        // 没有可读的 kind：直接空结果，不能退化成「不过滤」
        where += " AND 0";
    } else {
        where += " AND kind IN (";
        for (size_t i = 0; i < kinds.size(); ++i) {
            if (i) where += ",";
            where += "?";
            args.push_back(kinds[i]);
        }
        where += ")";
    }
    appendStatusFilter(where, args, status);
    if (!q.empty()) {
        where += " AND (target LIKE ? OR json_extract(payload,'$.file') LIKE ?"
                 " OR json_extract(payload,'$.component') LIKE ?)";
        args.push_back("%" + q + "%");
        args.push_back("%" + q + "%");
        args.push_back("%" + q + "%");
    }
    if (dev_scoped) {
        // 部署作业属于主机，不是设备：受限账号也要能看到自己有权读取的部署作业
        where += " AND (kind='deploy' OR ";
        if (devids.empty()) {
            where += "0)";
        } else {
            where += "target IN (";
            for (size_t i = 0; i < devids.size(); ++i) {
                if (i) where += ",";
                where += "?";
                args.push_back(devids[i]);
            }
            where += "))";
        }
    }
}

}  // namespace

bool AdminDb::taskList(const TaskQuery& q, int page, int per_page, std::string& json_out,
                       int& total) {
    if (page < 1) page = 1;
    if (per_page < 1) per_page = 20;
    if (per_page > 200) per_page = 200;
    std::lock_guard<std::mutex> lk(mu_);

    std::string where = " WHERE 1=1";
    std::vector<std::string> args;
    buildTaskFilter(where, args, q.kinds, q.status, q.q, q.devids, q.dev_scoped);
    if (!q.batch.empty()) {
        where += " AND batch_id=?";
        args.push_back(q.batch);
    }

    // 排序键白名单：只接受下面这几个列名常量，其他一律回默认（id 倒序），不拼用户输入
    std::string order = "id DESC";
    if (q.sort == "id" || q.sort == "target" || q.sort == "status" || q.sort == "file_name" ||
        q.sort == "file_size" || q.sort == "created_ms" || q.sort == "finished_ms" ||
        q.sort == "deadline_ms") {
        order = q.sort + (q.dir >= 0 ? " ASC" : " DESC");
        if (q.sort != "id") order += ", id DESC";
    }

    total = 0;
    {
        DbStmt cnt(db_, "SELECT COUNT(*) FROM tasks" + where);
        if (!cnt.ok()) return false;
        for (const auto& a : args) cnt.b(a);
        if (cnt.row()) total = (int)sqlite3_column_int64(cnt.get(), 0);
    }

    std::string sql = std::string("SELECT ") + kTaskCols + " FROM tasks" + where +
                      " ORDER BY " + order + " LIMIT ? OFFSET ?";
    DbStmt st(db_, sql);
    if (!st.ok()) return false;
    for (const auto& a : args) st.b(a);
    st.b(per_page).b((page - 1) * per_page);
    json arr = json::array();
    while (st.row()) arr.push_back(taskRow(st.get()));
    json_out = arr.dump();
    return true;
}

bool AdminDb::taskSummary(const std::vector<std::string>& kinds,
                           const std::vector<std::string>& devids, bool dev_scoped,
                           std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string where = " WHERE 1=1";
    std::vector<std::string> args;
    buildTaskFilter(where, args, kinds, std::string(), std::string(), devids, dev_scoped);
    std::string sql = "SELECT status,COUNT(*) FROM tasks" + where + " GROUP BY status";
    DbStmt q(db_, sql);
    if (!q.ok()) return false;
    for (const auto& a : args) q.b(a);
    long long all = 0, active = 0, done = 0, failed = 0, conflict = 0;
    while (q.row()) {
        std::string s = dbColText(q.get(), 0);
        long long n = sqlite3_column_int64(q.get(), 1);
        all += n;
        if (s == "success") done += n;
        else if (s == "conflict") conflict += n;
        else if (s == "failed" || s == "timeout" || s == "unsupported") failed += n;
        else if (s == "canceled") { /* 已取消：计入全部，不算进行中 */ }
        else active += n;
    }
    json j;
    j["all"] = all;
    j["active"] = active;
    j["done"] = done;
    j["failed"] = failed;
    j["conflict"] = conflict;
    json_out = j.dump();
    return true;
}

bool AdminDb::taskGet(long long id, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, std::string("SELECT ") + kTaskCols + " FROM tasks WHERE id=?");
    if (!q.ok()) return false;
    q.b(id);
    if (!q.row()) return false;
    json_out = taskRow(q.get()).dump();
    return true;
}

bool AdminDb::taskEvents(long long id, int limit, std::string& json_out) {
    if (limit <= 0) limit = 200;
    if (limit > 2000) limit = 2000;
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "SELECT ts_ms,level,step,message FROM task_events"
                  " WHERE task_id=? ORDER BY id DESC LIMIT ?");
    if (!q.ok()) return false;
    q.b(id).b(limit);
    json arr = json::array();
    while (q.row()) {
        json j;
        j["ts_ms"] = (long long)sqlite3_column_int64(q.get(), 0);
        j["level"] = dbColText(q.get(), 1);
        j["step"] = dbColText(q.get(), 2);
        j["message"] = dbColText(q.get(), 3);
        arr.push_back(j);
    }
    // 查的时候按倒序取最近 N 条，返回前翻回时间顺序
    std::reverse(arr.begin(), arr.end());
    json_out = arr.dump();
    return true;
}

bool AdminDb::taskSetCanceled(long long id, const std::string& error) {
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "UPDATE tasks SET status='canceled', error=?, finished_ms=?"
                  " WHERE id=? AND status IN ('scheduled','queued','running','waiting','pending')");
    if (!q.ok()) return false;
    q.b(error).b(nowMs()).b(id);
    return q.done();
}

bool AdminDb::taskEventAdd(long long id, const std::string& level, const std::string& step,
                           const std::string& message) {
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "INSERT INTO task_events(task_id,ts_ms,level,step,message) VALUES(?,?,?,?,?)");
    if (!q.ok()) return false;
    q.b(id).b(nowMs()).b(level).b(step).b(message);
    return q.done();
}

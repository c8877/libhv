// 插件 IDE 智能开发：提示词库、运行记录与流水线作业 DB 层。
#include "core/admin_db.hpp"

#include "cpputil/json.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <chrono>
#include <string>

using nlohmann::json;

namespace {

long long nowMs() {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string colText(sqlite3_stmt* st, int col) {
    const unsigned char* p = sqlite3_column_text(st, col);
    return p ? std::string((const char*)p) : std::string();
}

json rowPrompt(sqlite3_stmt* st) {
    return json{
        {"id", (long long)sqlite3_column_int64(st, 0)},
        {"stage", colText(st, 1)},
        {"name", colText(st, 2)},
        {"version", (int)sqlite3_column_int(st, 3)},
        {"status", colText(st, 4)},
        {"content", colText(st, 5)},
        {"description", colText(st, 6)},
        {"variables", json::parse(colText(st, 7), nullptr, false).is_array()
                          ? json::parse(colText(st, 7), nullptr, false)
                          : json::array()},
        {"tags", json::parse(colText(st, 8), nullptr, false).is_array()
                     ? json::parse(colText(st, 8), nullptr, false)
                     : json::array()},
        {"source", colText(st, 9)},
        {"parent_id", (long long)sqlite3_column_int64(st, 10)},
        {"use_count", (long long)sqlite3_column_int64(st, 11)},
        {"success_count", (long long)sqlite3_column_int64(st, 12)},
        {"fail_count", (long long)sqlite3_column_int64(st, 13)},
        {"avg_ms", (long long)sqlite3_column_int64(st, 14)},
        {"last_used_ms", (long long)sqlite3_column_int64(st, 15)},
        {"created_by", colText(st, 16)},
        {"created_ms", (long long)sqlite3_column_int64(st, 17)},
        {"updated_ms", (long long)sqlite3_column_int64(st, 18)},
    };
}

const char* kPromptCols =
    "id,stage,name,version,status,content,description,variables_json,tags_json,source,parent_id,"
    "use_count,success_count,fail_count,avg_ms,last_used_ms,created_by,created_ms,updated_ms";

json rowRun(sqlite3_stmt* st) {
    return json{
        {"id", (long long)sqlite3_column_int64(st, 0)},
        {"prompt_id", (long long)sqlite3_column_int64(st, 1)},
        {"prompt_version", (int)sqlite3_column_int(st, 2)},
        {"stage", colText(st, 3)},
        {"project_id", (long long)sqlite3_column_int64(st, 4)},
        {"devid", colText(st, 5)},
        {"agent", colText(st, 6)},
        {"model", colText(st, 7)},
        {"ok", sqlite3_column_int(st, 8) != 0},
        {"error", colText(st, 9)},
        {"duration_ms", (long long)sqlite3_column_int64(st, 10)},
        {"feedback", (int)sqlite3_column_int(st, 11)},
        {"notes", colText(st, 12)},
        {"created_by", colText(st, 13)},
        {"created_ms", (long long)sqlite3_column_int64(st, 14)},
    };
}

json rowJob(sqlite3_stmt* st) {
    auto parseObj = [](const std::string& s) {
        json j = json::parse(s, nullptr, false);
        return j.is_object() ? j : json::object();
    };
    auto parseArr = [](const std::string& s) {
        json j = json::parse(s, nullptr, false);
        return j.is_array() ? j : json::array();
    };
    json result = parseObj(colText(st, 9));
    json stages = parseArr(colText(st, 8));
    // stages_json 列保存的是初始阶段名；运行时进度/状态/详情在 result.stages，
    // 对外统一通过 top-level stages 暴露给前端与接口调用方。
    if (result.contains("stages") && result["stages"].is_array()) stages = result["stages"];
    return json{
        {"id", (long long)sqlite3_column_int64(st, 0)},
        {"project_id", (long long)sqlite3_column_int64(st, 1)},
        {"owner_user_id", (long long)sqlite3_column_int64(st, 2)},
        {"owner_username", colText(st, 3)},
        {"status", colText(st, 4)},
        {"stage", colText(st, 5)},
        {"target", parseObj(colText(st, 6))},
        {"intent", colText(st, 7)},
        {"stages", stages},
        {"result", result},
        {"error", colText(st, 10)},
        {"created_ms", (long long)sqlite3_column_int64(st, 11)},
        {"updated_ms", (long long)sqlite3_column_int64(st, 12)},
        {"finished_ms", (long long)sqlite3_column_int64(st, 13)},
        {"device_id", colText(st, 14)},
        {"title", colText(st, 15)},
        {"progress", parseObj(colText(st, 16))},
        {"cancel_requested", sqlite3_column_int(st, 17) != 0},
        {"heartbeat_ms", (long long)sqlite3_column_int64(st, 18)},
    };
}

const char* kJobCols =
    "id,project_id,owner_user_id,owner_username,status,stage,target_json,intent,stages_json,"
    "result_json,error,created_ms,updated_ms,finished_ms,device_id,title,progress_json,"
    "cancel_requested,heartbeat_ms";

} // namespace

bool AdminDb::pluginIdePromptList(const std::string& stage, const std::string& status, int page,
                                  int page_size, std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::lock_guard<std::mutex> lk(mu_);
    std::string where = " WHERE 1=1";
    if (!stage.empty()) where += " AND stage=?";
    if (!status.empty()) where += " AND status=?";
    auto bindFilter = [&](sqlite3_stmt* st) {
        int idx = 1;
        if (!stage.empty()) sqlite3_bind_text(st, idx++, stage.c_str(), -1, SQLITE_TRANSIENT);
        if (!status.empty()) sqlite3_bind_text(st, idx++, status.c_str(), -1, SQLITE_TRANSIENT);
        return idx;
    };
    long long total = 0;
    sqlite3_stmt* st = nullptr;
    std::string csql = "SELECT COUNT(*) FROM plugin_ide_prompts" + where;
    if (sqlite3_prepare_v2(db_, csql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    bindFilter(st);
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    std::string sql = std::string("SELECT ") + kPromptCols + " FROM plugin_ide_prompts" + where +
                      " ORDER BY stage, updated_ms DESC, id DESC LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = bindFilter(st);
    sqlite3_bind_int(st, idx, page_size);
    sqlite3_bind_int(st, idx + 1, (page - 1) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) items.push_back(rowPrompt(st));
    sqlite3_finalize(st);
    json out{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size}};
    json_out = out.dump();
    return true;
}

bool AdminDb::pluginIdePromptGet(long long id, std::string& json_out, bool& found) {
    found = false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    std::string sql = std::string("SELECT ") + kPromptCols + " FROM plugin_ide_prompts WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = true;
        json_out = rowPrompt(st).dump();
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginIdePromptActive(const std::string& stage, std::string& json_out, bool& found) {
    found = false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    std::string sql = std::string("SELECT ") + kPromptCols +
                      " FROM plugin_ide_prompts WHERE stage=? AND status='active'"
                      " ORDER BY updated_ms DESC, id DESC LIMIT 1";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, stage.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = true;
        json_out = rowPrompt(st).dump();
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginIdePromptCreate(const std::string& stage, const std::string& name,
                                    const std::string& content, const std::string& description,
                                    const std::string& variables_json,
                                    const std::string& tags_json, const std::string& source,
                                    long long parent_id, const std::string& status,
                                    const std::string& actor, long long& out_id, std::string& err) {
    if (stage.empty() || content.empty()) {
        err = "stage 与 content 不能为空";
        return false;
    }
    if (content.size() > 64 * 1024) {
        err = "提示词内容超过 64KB";
        return false;
    }
    std::string st = status == "draft" || status == "archived" ? status : "active";
    std::lock_guard<std::mutex> lk(mu_);
    long long ver = 1;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT COALESCE(MAX(version),0) FROM plugin_ide_prompts WHERE stage=? AND name=?",
            -1, &stmt, nullptr) != SQLITE_OK) {
        err = "查询提示词版本失败";
        return false;
    }
    sqlite3_bind_text(stmt, 1, stage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW) ver = sqlite3_column_int64(stmt, 0) + 1;
    sqlite3_finalize(stmt);
    long long now = nowMs();
    if (st == "active") {
        sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        sqlite3_prepare_v2(db_,
            "UPDATE plugin_ide_prompts SET status='archived', updated_ms=? WHERE stage=? AND status='active'",
            -1, &stmt, nullptr);
        sqlite3_bind_int64(stmt, 1, now);
        sqlite3_bind_text(stmt, 2, stage.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
    std::string sql =
        "INSERT INTO plugin_ide_prompts(stage,name,version,status,content,description,"
        "variables_json,tags_json,source,parent_id,created_by,created_ms,updated_ms)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        if (st == "active") sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        err = "创建提示词失败";
        return false;
    }
    sqlite3_bind_text(stmt, 1, stage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 3, (int)ver);
    sqlite3_bind_text(stmt, 4, st.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, content.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, description.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, variables_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 8, tags_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 9, source.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 10, parent_id);
    sqlite3_bind_text(stmt, 11, actor.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 12, now);
    sqlite3_bind_int64(stmt, 13, now);
    bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    if (!ok) {
        if (st == "active") sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        err = "写入提示词失败";
        return false;
    }
    out_id = sqlite3_last_insert_rowid(db_);
    if (st == "active") sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr);
    return true;
}

bool AdminDb::pluginIdePromptUpdate(long long id, bool set_content, const std::string& content,
                                    bool set_name, const std::string& name, bool set_description,
                                    const std::string& description, bool set_status,
                                    const std::string& status, std::string& err) {
    if (set_content && (content.empty() || content.size() > 64 * 1024)) {
        err = "提示词内容不能为空且不超过 64KB";
        return false;
    }
    if (set_status && status != "active" && status != "draft" && status != "archived") {
        err = "status 只能是 active/draft/archived";
        return false;
    }
    if (set_status && status == "active") {
        std::string stage_out;
        if (!pluginIdePromptActivate(id, stage_out, err)) return false;
        // 激活后再更新其余字段（如同时给出）
        if (!set_content && !set_name && !set_description) return true;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT 1 FROM plugin_ide_prompts WHERE id=?", -1, &st, nullptr) !=
        SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, id);
    bool exists = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    if (!exists) {
        err = "提示词不存在";
        return false;
    }
    std::string sql = "UPDATE plugin_ide_prompts SET updated_ms=?";
    if (set_content) sql += ",content=?";
    if (set_name) sql += ",name=?";
    if (set_description) sql += ",description=?";
    if (set_status && status != "active") sql += ",status=?";
    sql += " WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
        err = "更新提示词失败";
        return false;
    }
    int idx = 1;
    sqlite3_bind_int64(st, idx++, nowMs());
    if (set_content) sqlite3_bind_text(st, idx++, content.c_str(), -1, SQLITE_TRANSIENT);
    if (set_name) sqlite3_bind_text(st, idx++, name.c_str(), -1, SQLITE_TRANSIENT);
    if (set_description) sqlite3_bind_text(st, idx++, description.c_str(), -1, SQLITE_TRANSIENT);
    if (set_status && status != "active")
        sqlite3_bind_text(st, idx++, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, idx++, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        err = "保存提示词失败";
        return false;
    }
    return true;
}

bool AdminDb::pluginIdePromptActivate(long long id, std::string& stage_out, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT stage FROM plugin_ide_prompts WHERE id=?", -1, &st,
                           nullptr) != SQLITE_OK) {
        err = "查询提示词失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    bool found = false;
    std::string stage;
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = true;
        stage = colText(st, 0);
    }
    sqlite3_finalize(st);
    if (!found) {
        err = "提示词不存在";
        return false;
    }
    long long now = nowMs();
    sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    sqlite3_prepare_v2(db_,
        "UPDATE plugin_ide_prompts SET status='archived', updated_ms=? WHERE stage=? AND status='active' AND id<>?",
        -1, &st, nullptr);
    sqlite3_bind_int64(st, 1, now);
    sqlite3_bind_text(st, 2, stage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, id);
    sqlite3_step(st);
    sqlite3_finalize(st);
    sqlite3_prepare_v2(db_,
        "UPDATE plugin_ide_prompts SET status='active', updated_ms=? WHERE id=?", -1, &st,
        nullptr);
    sqlite3_bind_int64(st, 1, now);
    sqlite3_bind_int64(st, 2, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        err = "激活提示词失败";
        return false;
    }
    sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr);
    stage_out = stage;
    return true;
}

bool AdminDb::pluginIdePromptDelete(long long id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT status FROM plugin_ide_prompts WHERE id=?", -1, &st,
                           nullptr) != SQLITE_OK) {
        err = "查询提示词失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        err = "提示词不存在";
        return false;
    }
    std::string status = colText(st, 0);
    sqlite3_finalize(st);
    if (status == "active") {
        err = "当前激活版本不能删除，请先激活其他版本";
        return false;
    }
    sqlite3_prepare_v2(db_, "DELETE FROM plugin_ide_prompts WHERE id=?", -1, &st, nullptr);
    sqlite3_bind_int64(st, 1, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        err = "删除提示词失败";
        return false;
    }
    return true;
}

bool AdminDb::pluginIdePromptRecordRun(long long prompt_id, const std::string& stage,
                                       long long project_id, const std::string& devid,
                                       const std::string& agent, const std::string& model, bool ok,
                                       const std::string& error, long long duration_ms,
                                       const std::string& notes, const std::string& actor,
                                       long long& run_id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    long long now = nowMs();
    int pver = 0;
    if (prompt_id > 0) {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT version FROM plugin_ide_prompts WHERE id=?", -1, &st,
                               nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, prompt_id);
            if (sqlite3_step(st) == SQLITE_ROW) pver = sqlite3_column_int(st, 0);
            sqlite3_finalize(st);
        }
    }
    sqlite3_stmt* st = nullptr;
    std::string sql =
        "INSERT INTO plugin_ide_prompt_runs(prompt_id,prompt_version,stage,project_id,devid,agent,"
        "model,ok,error,duration_ms,feedback,notes,created_by,created_ms)"
        " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
        err = "写入运行记录失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, prompt_id);
    sqlite3_bind_int(st, 2, pver);
    sqlite3_bind_text(st, 3, stage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, project_id);
    sqlite3_bind_text(st, 5, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, agent.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 7, model.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 8, ok ? 1 : 0);
    sqlite3_bind_text(st, 9, error.substr(0, 500).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 10, duration_ms);
    sqlite3_bind_int(st, 11, 0);
    sqlite3_bind_text(st, 12, notes.substr(0, 500).c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 13, actor.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 14, now);
    bool ok2 = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok2) {
        err = "写入运行记录失败";
        return false;
    }
    run_id = sqlite3_last_insert_rowid(db_);
    if (prompt_id > 0) {
        std::string usql =
            "UPDATE plugin_ide_prompts SET use_count=use_count+1,"
            " success_count=success_count+?, fail_count=fail_count+?,"
            " avg_ms=CASE WHEN use_count<=0 THEN ? ELSE (avg_ms*use_count + ?)/(use_count+1) END,"
            " last_used_ms=?, updated_ms=? WHERE id=?";
        if (sqlite3_prepare_v2(db_, usql.c_str(), -1, &st, nullptr) == SQLITE_OK) {
            int add_ok = ok ? 1 : 0, add_fail = ok ? 0 : 1;
            sqlite3_bind_int(st, 1, add_ok);
            sqlite3_bind_int(st, 2, add_fail);
            sqlite3_bind_int64(st, 3, duration_ms);
            sqlite3_bind_int64(st, 4, duration_ms);
            sqlite3_bind_int64(st, 5, now);
            sqlite3_bind_int64(st, 6, now);
            sqlite3_bind_int64(st, 7, prompt_id);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
    }
    return true;
}

bool AdminDb::pluginIdePromptRuns(const std::string& stage, long long project_id, int page,
                                  int page_size, std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::lock_guard<std::mutex> lk(mu_);
    std::string where = " WHERE 1=1";
    if (!stage.empty()) where += " AND stage=?";
    if (project_id > 0) where += " AND project_id=?";
    auto bindFilter = [&](sqlite3_stmt* st) {
        int idx = 1;
        if (!stage.empty()) sqlite3_bind_text(st, idx++, stage.c_str(), -1, SQLITE_TRANSIENT);
        if (project_id > 0) sqlite3_bind_int64(st, idx++, project_id);
        return idx;
    };
    long long total = 0;
    sqlite3_stmt* st = nullptr;
    std::string csql = "SELECT COUNT(*) FROM plugin_ide_prompt_runs" + where;
    if (sqlite3_prepare_v2(db_, csql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    bindFilter(st);
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    std::string sql =
        "SELECT id,prompt_id,prompt_version,stage,project_id,devid,agent,model,ok,error,"
        "duration_ms,feedback,notes,created_by,created_ms FROM plugin_ide_prompt_runs" +
        where + " ORDER BY created_ms DESC, id DESC LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = bindFilter(st);
    sqlite3_bind_int(st, idx, page_size);
    sqlite3_bind_int(st, idx + 1, (page - 1) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) items.push_back(rowRun(st));
    sqlite3_finalize(st);
    json out{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size}};
    json_out = out.dump();
    return true;
}

bool AdminDb::pluginIdeJobCreate(long long project_id, long long owner_user_id,
                                 const std::string& owner_username, const std::string& target_json,
                                 const std::string& intent, const std::string& stages_json,
                                 const std::string& state_json, long long& out_id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* check = "SELECT EXISTS(SELECT 1 FROM plugin_ide_projects WHERE id=?1),"
                        "EXISTS(SELECT 1 FROM plugin_ide_jobs WHERE project_id=?1 AND status IN ('queued','running'))";
    if (sqlite3_prepare_v2(db_, check, -1, &st, nullptr) != SQLITE_OK) {
        err = "检查流水线项目失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, project_id);
    const bool checked = sqlite3_step(st) == SQLITE_ROW;
    const bool project_exists = checked && sqlite3_column_int(st, 0);
    const bool busy = checked && sqlite3_column_int(st, 1);
    sqlite3_finalize(st);
    if (!checked || !project_exists || busy) {
        err = !checked ? "检查流水线项目失败" : !project_exists ? "项目不存在" : "项目有进行中的开发任务";
        return false;
    }
    const long long now = nowMs();
    std::string sql =
        "INSERT INTO plugin_ide_jobs(project_id,owner_user_id,owner_username,status,stage,"
        "target_json,intent,stages_json,result_json,error,created_ms,updated_ms,finished_ms,"
        "device_id,title,progress_json,cancel_requested,heartbeat_ms)"
        " VALUES(?,?,?,'queued','',?,?,?,'{}','',?,?,0,?,?,?,?,?)";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
        err = "创建流水线作业失败";
        return false;
    }
    if (!exec("BEGIN IMMEDIATE", err)) {
        sqlite3_finalize(st);
        return false;
    }
    sqlite3_bind_int64(st, 1, project_id);
    sqlite3_bind_int64(st, 2, owner_user_id);
    sqlite3_bind_text(st, 3, owner_username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, target_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, intent.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, stages_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 7, now);
    sqlite3_bind_int64(st, 8, now);
    json target = json::parse(target_json, nullptr, false);
    std::string devid = target.is_object() && target.contains("devid") && target["devid"].is_string()
                            ? target["devid"].get<std::string>() : std::string();
    size_t title_end = std::min<size_t>(120, intent.size());
    while (title_end < intent.size() && (static_cast<unsigned char>(intent[title_end]) & 0xc0) == 0x80)
        --title_end;
    const std::string title = intent.substr(0, title_end);
    sqlite3_bind_text(st, 9, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 10, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 11, "{}", -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 12, 0);
    sqlite3_bind_int64(st, 13, now);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    const long long id = sqlite3_last_insert_rowid(db_);
    if (ok) ok = putIdeRuntimeLocked(id, state_json, err) && exec("COMMIT", err);
    if (!ok) {
        std::string ignored;
        exec("ROLLBACK", ignored);
        err = "创建流水线作业失败";
        return false;
    }
    out_id = id;
    return true;
}

bool AdminDb::pluginIdeJobProgress(long long id, const std::string& status, const std::string& stage,
                                   const std::string& result_json, const std::string& error,
                                   long long finished_ms, const std::string& progress_json,
                                   long long heartbeat_ms, const std::string& state_json,
                                   std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "UPDATE plugin_ide_jobs SET status=?,stage=?,result_json=?,error=?,"
                      "progress_json=?,heartbeat_ms=?,updated_ms=?,"
                      "finished_ms=CASE WHEN ?>0 THEN ? ELSE finished_ms END WHERE id=? "
                      "AND status IN ('queued','running')";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = "更新流水线进度失败";
        return false;
    }
    long long now = nowMs();
    sqlite3_bind_text(st, 1, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, stage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, result_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, error.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, progress_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, heartbeat_ms > 0 ? heartbeat_ms : now);
    sqlite3_bind_int64(st, 7, now);
    sqlite3_bind_int64(st, 8, finished_ms);
    sqlite3_bind_int64(st, 9, finished_ms);
    sqlite3_bind_int64(st, 10, id);
    if (!exec("BEGIN IMMEDIATE", err)) {
        sqlite3_finalize(st);
        return false;
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db_) == 1;
    sqlite3_finalize(st);
    if (ok) ok = (state_json.empty() || putIdeRuntimeLocked(id, state_json, err)) && exec("COMMIT", err);
    if (!ok) {
        std::string ignored;
        exec("ROLLBACK", ignored);
    }
    if (!ok) err = "更新流水线进度失败";
    return ok;
}

bool AdminDb::pluginIdeJobRequestCancel(long long id, bool& changed, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "UPDATE plugin_ide_jobs SET cancel_requested=1,updated_ms=? "
                      "WHERE id=? AND status NOT IN ('succeeded','failed','cancelled','timeout')";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = "请求取消流水线失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, nowMs());
    sqlite3_bind_int64(st, 2, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    changed = ok && sqlite3_changes(db_) > 0;
    sqlite3_finalize(st);
    if (!ok) err = "请求取消流水线失败";
    return ok;
}

bool AdminDb::pluginIdeJobListAll(const std::string& status, const std::string& devid,
                                long long project_id, long long owner_user_id,
                                int page, int page_size, std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::lock_guard<std::mutex> lk(mu_);
    std::string where = " WHERE 1=1";
    if (!status.empty()) where += " AND status=?";
    if (!devid.empty()) where += " AND device_id=?";
    if (project_id > 0) where += " AND project_id=?";
    if (owner_user_id > 0) where += " AND owner_user_id=?";
    auto bind = [&](sqlite3_stmt* st) {
        int i = 1;
        if (!status.empty()) sqlite3_bind_text(st, i++, status.c_str(), -1, SQLITE_TRANSIENT);
        if (!devid.empty()) sqlite3_bind_text(st, i++, devid.c_str(), -1, SQLITE_TRANSIENT);
        if (project_id > 0) sqlite3_bind_int64(st, i++, project_id);
        if (owner_user_id > 0) sqlite3_bind_int64(st, i++, owner_user_id);
        return i;
    };
    long long total = 0;
    sqlite3_stmt* st = nullptr;
    std::string count_sql = "SELECT COUNT(*) FROM plugin_ide_jobs" + where;
    if (sqlite3_prepare_v2(db_, count_sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    bind(st);
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    std::string sql = std::string("SELECT ") + kJobCols + " FROM plugin_ide_jobs" + where +
                      " ORDER BY CASE WHEN status IN ('queued','running') THEN 0 ELSE 1 END, updated_ms DESC, id DESC LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int i = bind(st);
    sqlite3_bind_int(st, i++, page_size);
    sqlite3_bind_int64(st, i, (page - 1LL) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) items.push_back(rowJob(st));
    sqlite3_finalize(st);
    json_out = json{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size}}.dump();
    return true;
}

bool AdminDb::pluginIdeActiveIds(std::vector<long long>& ids) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT id FROM plugin_ide_jobs WHERE status IN ('queued','running') ORDER BY id";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) ids.push_back(dbColInt(st, 0));
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::pluginIdeJobRuntimeGet(long long id, std::string& json_out, bool& found) {
    found = false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "SELECT state_json FROM plugin_ide_job_runtime WHERE job_id=?";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = true;
        json_out = dbColText(st, 0);
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::putIdeRuntimeLocked(long long id, const std::string& state_json, std::string& err) {
    sqlite3_stmt* st = nullptr;
    const char* sql = "INSERT INTO plugin_ide_job_runtime(job_id,state_json,updated_ms) VALUES(?,?,?) "
                      "ON CONFLICT(job_id) DO UPDATE SET state_json=excluded.state_json,updated_ms=excluded.updated_ms";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
        err = "保存流水线 runtime 失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_text(st, 2, state_json.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = "保存流水线 runtime 失败";
    return ok;
}

bool AdminDb::pluginIdeJobGet(long long id, std::string& json_out, bool& found) {
    found = false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    std::string sql = std::string("SELECT ") + kJobCols + " FROM plugin_ide_jobs WHERE id=?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = true;
        json_out = rowJob(st).dump();
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginIdeJobList(long long project_id, int page, int page_size,
                               std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::lock_guard<std::mutex> lk(mu_);
    std::string where = project_id > 0 ? " WHERE project_id=?" : "";
    long long total = 0;
    sqlite3_stmt* st = nullptr;
    std::string csql = "SELECT COUNT(*) FROM plugin_ide_jobs" + where;
    if (sqlite3_prepare_v2(db_, csql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    if (project_id > 0) sqlite3_bind_int64(st, 1, project_id);
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    std::string sql = std::string("SELECT ") + kJobCols + " FROM plugin_ide_jobs" + where +
                      " ORDER BY id DESC LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = 1;
    if (project_id > 0) sqlite3_bind_int64(st, idx++, project_id);
    sqlite3_bind_int(st, idx, page_size);
    sqlite3_bind_int(st, idx + 1, (page - 1) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) items.push_back(rowJob(st));
    sqlite3_finalize(st);
    json out{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size}};
    json_out = out.dump();
    return true;
}
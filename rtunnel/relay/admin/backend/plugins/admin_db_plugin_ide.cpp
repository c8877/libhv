// 插件 IDE 项目 DB 层：草稿项目只存 spec_json，按归属过滤与分页；开发历史事件表。
#include "core/admin_db.hpp"

#include "plugins/plugin_ide_history.hpp"
#include "common/sha256.hpp"
#include "cpputil/json.hpp"

#include "sqlite3.h"

#include <cstdlib>
#include <set>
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
        j["evaluation"] = sqlite3_column_int(st, 9) != 0;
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

bool AdminDb::pluginIdeFeedbackProjects(const std::string& kind, const std::string& id, long long owner,
                                         long long user, long long token, json& projects) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql =
        "SELECT p.id,p.project_name,json_extract(p.spec_json,'$.plugin.version'),"
        " (SELECT json_object('devid',s.devid,'agent',s.agent) FROM plugin_ide_sessions s"
        " WHERE s.project_id=p.id AND s.user_id=?4 AND s.token_id=?5 ORDER BY s.rowid DESC LIMIT 1),"
        " EXISTS(SELECT 1 FROM plugin_versions v WHERE v.kind=?1 AND v.plugin_id=?2 AND v.ide_project_id=p.id) AS linked"
        " FROM plugin_ide_projects p WHERE p.kind=?1 AND p.plugin_id=?2 AND (?3=0 OR p.owner_user_id=?3)"
        " AND length(json_extract(p.spec_json,'$.source'))>0"
        " AND NOT EXISTS(SELECT 1 FROM plugin_ide_jobs j WHERE j.project_id=p.id AND json_type(j.target_json,'$.evaluation')='object')"
        " AND (EXISTS(SELECT 1 FROM plugin_versions v WHERE v.kind=?1 AND v.plugin_id=?2 AND v.ide_project_id=p.id)"
        " OR NOT EXISTS(SELECT 1 FROM plugin_versions v WHERE v.kind=?1 AND v.plugin_id=?2 AND v.ide_project_id>0))"
        " ORDER BY linked DESC,p.updated_ms DESC,p.id DESC LIMIT 50";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, owner);
    sqlite3_bind_int64(st, 4, user);
    sqlite3_bind_int64(st, 5, token);
    projects = json::array();
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        json project{{"id", sqlite3_column_int64(st, 0)}, {"project_name", colText(st, 1)},
                     {"base_version", colText(st, 2)}, {"linked", sqlite3_column_int(st, 4) != 0}};
        const auto target = json::parse(colText(st, 3), nullptr, false);
        if (target.is_object()) project["session_target"] = target;
        projects.push_back(std::move(project));
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

bool AdminDb::pluginIdeSessionGet(long long project, long long user, long long token, const std::string& devid,
                                  const std::string& agent, std::string& session) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT session_id FROM plugin_ide_sessions "
                                 "WHERE project_id=? AND user_id=? AND token_id=? AND devid=? AND agent=?",
                           -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, project);
    sqlite3_bind_int64(st, 2, user);
    sqlite3_bind_int64(st, 3, token);
    sqlite3_bind_text(st, 4, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, agent.c_str(), -1, SQLITE_TRANSIENT);
    const int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) session = colText(st, 0);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE || rc == SQLITE_ROW;
}

bool AdminDb::pluginIdeSessionSet(long long project, long long user, long long token, const std::string& devid,
                                  const std::string& agent, const std::string& session) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "INSERT OR REPLACE INTO plugin_ide_sessions VALUES(?,?,?,?,?,?)",
                           -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, project);
    sqlite3_bind_int64(st, 2, user);
    sqlite3_bind_int64(st, 3, token);
    sqlite3_bind_text(st, 4, devid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, agent.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, session.c_str(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool AdminDb::pluginIdeProjectGet(long long id, std::string& json_out, bool& found) {
    found = false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT id,owner_user_id,owner_username,kind,plugin_id,project_name,spec_json,created_ms,updated_ms,"
            " EXISTS(SELECT 1 FROM plugin_ide_jobs j WHERE j.project_id=p.id AND json_type(j.target_json,'$.evaluation')='object')"
            " FROM plugin_ide_projects p WHERE id=?",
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
                                     const std::string& spec_json, std::string& err, bool from_pipeline) {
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
            "UPDATE plugin_ide_projects SET kind=?1,plugin_id=?2,project_name=?3,spec_json=?4,updated_ms=?5 WHERE id=?6 "
            "AND (?7 OR NOT EXISTS(SELECT 1 FROM plugin_ide_jobs WHERE project_id=?6 "
            "AND (json_type(target_json,'$.evaluation')='object' OR "
            "(status IN ('queued','running') AND json_type(target_json,'$.feedback')='object'))))",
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
    sqlite3_bind_int(st, 7, from_pipeline);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) {
        err = "更新 IDE 项目失败";
        return false;
    }
    if (n == 0) {
        err = from_pipeline ? "项目不存在" : "项目不存在、为只读盲测项目或有正在执行的反馈迭代";
        return false;
    }
    return true;
}

bool AdminDb::pluginIdeProjectDelete(long long id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "DELETE FROM plugin_ide_projects WHERE id=?1 AND NOT EXISTS("
                      "SELECT 1 FROM plugin_ide_jobs WHERE project_id=?1 AND status IN ('queued','running')) AND NOT EXISTS("
                      "SELECT 1 FROM plugin_ide_jobs WHERE project_id=?1 AND json_type(target_json,'$.evaluation')='object')";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) {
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
        if (sqlite3_prepare_v2(db_, "SELECT 1 FROM plugin_ide_projects WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
            err = "删除 IDE 项目失败";
            return false;
        }
        sqlite3_bind_int64(st, 1, id);
        const int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc == SQLITE_ROW) {
            sqlite3_stmt* ev = nullptr;
            if (sqlite3_prepare_v2(db_, "SELECT 1 FROM plugin_ide_jobs WHERE project_id=? AND json_type(target_json,'$.evaluation')='object' LIMIT 1", -1, &ev, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(ev, 1, id);
                const bool evaluation = sqlite3_step(ev) == SQLITE_ROW;
                sqlite3_finalize(ev);
                if (evaluation) {
                    err = "项目是只读盲测项目";
                    return false;
                }
            }
        }
        err = rc == SQLITE_ROW ? "项目有进行中的开发任务" : rc == SQLITE_DONE ? "项目不存在" : "删除 IDE 项目失败";
        return false;
    }
    sqlite3_stmt* ev = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM plugin_ide_events WHERE project_id=?", -1, &ev, nullptr) ==
        SQLITE_OK) {
        sqlite3_bind_int64(ev, 1, id);
        sqlite3_step(ev);
        sqlite3_finalize(ev);
    }
    return true;
}

namespace {

const char* kEventCols =
    "id,project_id,seq,ts_ms,actor,source,kind,title,step,detail_json,snapshot_json,snapshot_hash,diff_json";

json parseObjOr(const std::string& s, bool want_array) {
    json j = json::parse(s, nullptr, false);
    if (want_array) return j.is_array() ? j : json::array();
    return j.is_object() ? j : json::object();
}

json rowEvent(sqlite3_stmt* st) {
    json j{{"id", (long long)sqlite3_column_int64(st, 0)},
           {"project_id", (long long)sqlite3_column_int64(st, 1)},
           {"seq", (long long)sqlite3_column_int64(st, 2)},
           {"ts_ms", (long long)sqlite3_column_int64(st, 3)},
           {"actor", colText(st, 4)},
           {"source", colText(st, 5)},
           {"kind", colText(st, 6)},
           {"title", colText(st, 7)},
           {"step", (int)sqlite3_column_int(st, 8)},
           {"detail", parseObjOr(colText(st, 9), false)},
           {"has_snapshot", sqlite3_column_type(st, 10) != SQLITE_NULL},
           {"snapshot_hash", colText(st, 11)},
           {"diff", parseObjOr(colText(st, 12), true)}};
    return j;
}

} // namespace

bool AdminDb::pluginIdeEventList(long long project_id, int page, int page_size, bool order_asc,
                                 std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::lock_guard<std::mutex> lk(mu_);
    long long total = 0, snapshots = 0, first_ms = 0, last_ms = 0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT COUNT(*), COALESCE(SUM(CASE WHEN snapshot_json IS NOT NULL THEN 1 ELSE 0 END),0),"
            " COALESCE(MIN(ts_ms),0), COALESCE(MAX(ts_ms),0) FROM plugin_ide_events WHERE project_id=?",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, project_id);
    if (sqlite3_step(st) == SQLITE_ROW) {
        total = sqlite3_column_int64(st, 0);
        snapshots = sqlite3_column_int64(st, 1);
        first_ms = sqlite3_column_int64(st, 2);
        last_ms = sqlite3_column_int64(st, 3);
    }
    sqlite3_finalize(st);
    std::string sql = std::string("SELECT ") + kEventCols +
                      " FROM plugin_ide_events WHERE project_id=? ORDER BY seq " +
                      (order_asc ? "ASC" : "DESC") + " LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, project_id);
    sqlite3_bind_int(st, 2, page_size);
    sqlite3_bind_int(st, 3, (page - 1) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) items.push_back(rowEvent(st));
    sqlite3_finalize(st);
    json out{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size},
            {"snapshot_count", snapshots}, {"first_ms", first_ms}, {"last_ms", last_ms}};
    json_out = out.dump();
    return true;
}

bool AdminDb::pluginIdeEventGet(long long project_id, long long event_id, std::string& json_out,
                                bool& found) {
    found = false;
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql = std::string("SELECT ") + kEventCols +
                      " FROM plugin_ide_events WHERE project_id=? AND id=?";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, project_id);
    sqlite3_bind_int64(st, 2, event_id);
    json ev;
    std::string own_snapshot;
    bool own_has = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        found = true;
        ev = rowEvent(st);
        if (sqlite3_column_type(st, 10) != SQLITE_NULL) {
            own_snapshot = colText(st, 10);
            own_has = true;
        }
    }
    sqlite3_finalize(st);
    if (!found) return true;
    if (own_has) {
        json sp = json::parse(own_snapshot, nullptr, false);
        ev["snapshot"] = sp.is_discarded() ? json(nullptr) : sp;
        ev["snapshot_seq"] = ev.value("seq", 0LL);
    } else {
        long long seq = ev.value("seq", 0LL);
        sqlite3_stmt* ps = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT seq,snapshot_json FROM plugin_ide_events WHERE project_id=? AND seq<=?"
                " AND snapshot_json IS NOT NULL ORDER BY seq DESC LIMIT 1",
                -1, &ps, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(ps, 1, project_id);
            sqlite3_bind_int64(ps, 2, seq);
            if (sqlite3_step(ps) == SQLITE_ROW) {
                json sp = json::parse(colText(ps, 1), nullptr, false);
                ev["snapshot"] = sp.is_discarded() ? json(nullptr) : sp;
                ev["snapshot_seq"] = (long long)sqlite3_column_int64(ps, 0);
            } else {
                ev["snapshot"] = nullptr;
            }
            sqlite3_finalize(ps);
        } else {
            ev["snapshot"] = nullptr;
        }
    }
    json_out = ev.dump();
    return true;
}

bool AdminDb::pluginIdeEventAppend(long long project_id, const std::string& actor,
                                   const std::string& source, const std::string& kind,
                                   const std::string& title, int step,
                                   const std::string& detail_json, const std::string& snapshot_json,
                                   std::string& json_out, std::string& err) {
    if (step < 0) step = 0;
    if (step > 4) step = 4;
    if (detail_json.size() > 64 * 1024) {
        err = "detail 过大（上限 64KB）";
        return false;
    }
    if (snapshot_json.size() > 512 * 1024) {
        err = "快照数据过大（上限 512KB）";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT 1 FROM plugin_ide_projects WHERE id=?", -1, &st, nullptr) !=
        SQLITE_OK) {
        err = "查询项目失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, project_id);
    bool exists = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    if (!exists) {
        err = "项目不存在";
        return false;
    }
    long long maxseq = 0;
    if (sqlite3_prepare_v2(db_, "SELECT COALESCE(MAX(seq),0) FROM plugin_ide_events WHERE project_id=?",
                           -1, &st, nullptr) != SQLITE_OK) {
        err = "查询历史序号失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, project_id);
    if (sqlite3_step(st) == SQLITE_ROW) maxseq = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    std::string prev_snapshot, prev_hash;
    bool has_prev = false;
    if (sqlite3_prepare_v2(db_,
            "SELECT snapshot_json,snapshot_hash FROM plugin_ide_events WHERE project_id=?"
            " AND snapshot_json IS NOT NULL ORDER BY seq DESC LIMIT 1",
            -1, &st, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, project_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            prev_snapshot = colText(st, 0);
            prev_hash = colText(st, 1);
            has_prev = true;
        }
        sqlite3_finalize(st);
    }
    bool has_snapshot = !snapshot_json.empty();
    std::string hash = has_snapshot ? rtutil::sha256Hex(snapshot_json) : std::string();
    if (kind == "ui.edit" && has_snapshot && has_prev && hash == prev_hash) {
        json_out = json{{"dedup", true}, {"has_snapshot", true}, {"snapshot_hash", hash}}.dump();
        return true;
    }
    json diff = json::array();
    if (has_snapshot && has_prev) {
        json pb = json::parse(prev_snapshot, nullptr, false);
        json nb = json::parse(snapshot_json, nullptr, false);
        if (!pb.is_discarded() && !nb.is_discarded()) diff = pluginide::diffJson(pb, nb);
    }
    std::string final_title = title;
    if (final_title.empty()) {
        if (has_snapshot && has_prev) {
            final_title = pluginide::autoTitle(diff);
            if (final_title == "无变化") final_title = "更新方案快照";
        } else if (has_snapshot) {
            final_title = "记录初始快照";
        } else {
            final_title = "操作记录";
        }
    }
    long long now = nowMs();
    long long seq = maxseq + 1;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_ide_events(project_id,seq,ts_ms,actor,source,kind,title,step,"
            "detail_json,snapshot_json,snapshot_hash,diff_json) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "写入开发历史失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, project_id);
    sqlite3_bind_int64(st, 2, seq);
    sqlite3_bind_int64(st, 3, now);
    sqlite3_bind_text(st, 4, actor.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, source.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 7, final_title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 8, step);
    sqlite3_bind_text(st, 9, detail_json.c_str(), -1, SQLITE_TRANSIENT);
    if (has_snapshot) sqlite3_bind_text(st, 10, snapshot_json.c_str(), -1, SQLITE_TRANSIENT);
    else sqlite3_bind_null(st, 10);
    sqlite3_bind_text(st, 11, hash.c_str(), -1, SQLITE_TRANSIENT);
    std::string diff_dump = diff.dump(-1, ' ', false, json::error_handler_t::replace);
    sqlite3_bind_text(st, 12, diff_dump.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) {
        err = "写入开发历史失败";
        return false;
    }
    long long id = sqlite3_last_insert_rowid(db_);
    json det = parseObjOr(detail_json, false);
    json ev{{"id", id}, {"project_id", project_id}, {"seq", seq}, {"ts_ms", now},
            {"actor", actor}, {"source", source}, {"kind", kind}, {"title", final_title},
            {"step", step}, {"detail", det}, {"diff", diff},
            {"has_snapshot", has_snapshot}, {"snapshot_hash", hash}, {"dedup", false}};
    json_out = ev.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}


bool AdminDb::pluginIdeMessageList(long long project_id, int page, int page_size, bool latest_first, std::string& json_out) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 100;
    if (page_size > 500) page_size = 500;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    long long total = 0;
    if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM plugin_ide_messages WHERE project_id=?", -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, project_id);
    if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    const std::string sql = std::string("SELECT id,ts_ms,actor_id,role,source,kind,text,meta_json FROM plugin_ide_messages WHERE project_id=? ORDER BY id ") +
        (latest_first ? "DESC" : "ASC") + " LIMIT ? OFFSET ?";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, project_id);
    sqlite3_bind_int(st, 2, page_size);
    sqlite3_bind_int64(st, 3, (page - 1LL) * page_size);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        const long long mid = sqlite3_column_int64(st, 0);
        json meta = json::parse(colText(st, 7), nullptr, false);
        if (!meta.is_object()) meta = json::object();
        json item{{"id", mid}, {"project_id", project_id}, {"ts_ms", (long long)sqlite3_column_int64(st, 1)},
                  {"actor_id", (long long)sqlite3_column_int64(st, 2)}, {"role", colText(st, 3)},
                  {"source", colText(st, 4)}, {"kind", colText(st, 5)}, {"text", colText(st, 6)}, {"meta", meta},
                  {"attachments", json::array()}};
        sqlite3_stmt* at = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT id,position,mime,width,height,sha256,annotations_json FROM plugin_ide_message_attachments WHERE message_id=? ORDER BY position ASC", -1, &at, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(at, 1, mid);
            while (sqlite3_step(at) == SQLITE_ROW) {
                json annotations = json::parse(colText(at, 6), nullptr, false);
                if (!annotations.is_array()) annotations = json::array();
                item["attachments"].push_back(json{{"id", (long long)sqlite3_column_int64(at, 0)},
                    {"position", sqlite3_column_int(at, 1)}, {"mime", colText(at, 2)},
                    {"width", sqlite3_column_int(at, 3)}, {"height", sqlite3_column_int(at, 4)},
                    {"sha256", colText(at, 5)}, {"annotations", annotations}});
            }
            sqlite3_finalize(at);
        }
        items.push_back(std::move(item));
    }
    sqlite3_finalize(st);
    json_out = json{{"items", items}, {"total", total}, {"page", page}, {"page_size", page_size}}.dump();
    return true;
}

bool AdminDb::pluginIdeMessageAppend(long long project_id, long long actor_id, const std::string& role,
                                     const std::string& source, const std::string& kind,
                                     const std::string& text, const json& meta,
                                     const std::vector<ReviewImage>* images, std::string& json_out,
                                     std::string& err) {
    if (project_id <= 0 || (role != "user" && role != "assistant" && role != "system")) { err = "会话消息参数不合法"; return false; }
    if (text.size() > 64 * 1024 || meta.dump().size() > 128 * 1024) { err = "会话消息过大"; return false; }
    const std::vector<ReviewImage> empty;
    const auto& in = images ? *images : empty;
    if (in.size() > kReviewImageCount) { err = "会话最多添加 6 张截图"; return false; }
    size_t total = 0;
    std::vector<const ReviewImage*> unique;
    std::set<std::string> seen;
    for (const auto& image : in) {
        if (image.bytes.empty() || image.bytes.size() > kReviewImageBytes) { err = "截图内容不合法或超过 8 MiB"; return false; }
        total += image.bytes.size();
        if (total > kReviewTotalBytes) { err = "截图总大小不能超过 16 MiB"; return false; }
        const std::string sha = rtutil::sha256Hex(image.bytes);
        if (seen.insert(sha).second) unique.push_back(&image);
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT 1 FROM plugin_ide_projects WHERE id=?", -1, &st, nullptr) != SQLITE_OK) { err = "查询 IDE 项目失败"; return false; }
    sqlite3_bind_int64(st, 1, project_id);
    const bool exists = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    if (!exists) { err = "项目不存在"; return false; }
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) { err = "写入会话失败"; return false; }
    auto rollback = [&]() { sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr); return false; };
    const long long now = nowMs();
    if (sqlite3_prepare_v2(db_, "INSERT INTO plugin_ide_messages(project_id,ts_ms,actor_id,role,source,kind,text,meta_json) VALUES(?,?,?,?,?,?,?,?)", -1, &st, nullptr) != SQLITE_OK) { err = "创建会话消息失败"; return rollback(); }
    sqlite3_bind_int64(st, 1, project_id); sqlite3_bind_int64(st, 2, now); sqlite3_bind_int64(st, 3, actor_id);
    sqlite3_bind_text(st, 4, role.c_str(), -1, SQLITE_TRANSIENT); sqlite3_bind_text(st, 5, source.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, kind.c_str(), -1, SQLITE_TRANSIENT); sqlite3_bind_text(st, 7, text.c_str(), -1, SQLITE_TRANSIENT);
    const std::string meta_text = meta.is_object() ? meta.dump(-1, ' ', false, json::error_handler_t::replace) : "{}";
    sqlite3_bind_text(st, 8, meta_text.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_DONE) { sqlite3_finalize(st); err = "创建会话消息失败"; return rollback(); }
    sqlite3_finalize(st);
    const long long message_id = sqlite3_last_insert_rowid(db_);
    int position = 0;
    json attachments = json::array();
    for (const auto* image : unique) {
        const std::string sha = rtutil::sha256Hex(image->bytes);
        const std::string annotations = image->annotations.is_array() ? image->annotations.dump() : "[]";
        if (sqlite3_prepare_v2(db_, "INSERT INTO plugin_ide_message_attachments(message_id,position,mime,width,height,sha256,annotations_json,image) VALUES(?,?,?,?,?,?,?,?)", -1, &st, nullptr) != SQLITE_OK) { err = "保存会话截图失败"; return rollback(); }
        sqlite3_bind_int64(st, 1, message_id); sqlite3_bind_int(st, 2, position); sqlite3_bind_text(st, 3, image->mime.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 4, image->width); sqlite3_bind_int(st, 5, image->height); sqlite3_bind_text(st, 6, sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 7, annotations.c_str(), -1, SQLITE_TRANSIENT); sqlite3_bind_blob(st, 8, image->bytes.data(), (int)image->bytes.size(), SQLITE_TRANSIENT);
        if (sqlite3_step(st) != SQLITE_DONE) { sqlite3_finalize(st); err = "保存会话截图失败"; return rollback(); }
        sqlite3_finalize(st);
        attachments.push_back(json{{"id", sqlite3_last_insert_rowid(db_)}, {"position", position}, {"mime", image->mime}, {"width", image->width}, {"height", image->height}, {"sha256", sha}, {"annotations", image->annotations.is_array() ? image->annotations : json::array()}});
        ++position;
    }
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) { err = "提交会话消息失败"; return rollback(); }
    json_out = json{{"id", message_id}, {"project_id", project_id}, {"ts_ms", now}, {"actor_id", actor_id},
                    {"role", role}, {"source", source}, {"kind", kind}, {"text", text},
                    {"meta", meta.is_object() ? meta : json::object()}, {"attachments", attachments}}.dump();
    return true;
}

bool AdminDb::pluginIdeMessageImages(long long project_id, long long message_id, long long actor_id,
                                     const char* source, bool read_bytes, std::vector<ReviewImage>& images) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const std::string sql = std::string("SELECT a.id,a.mime,a.annotations_json,") + (read_bytes ? "a.image" : "NULL") +
        " FROM plugin_ide_messages m LEFT JOIN plugin_ide_message_attachments a ON a.message_id=m.id"
        " WHERE m.project_id=? AND m.id=? AND m.actor_id=? AND m.role='user' AND m.source=? ORDER BY a.position";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, project_id);
    sqlite3_bind_int64(st, 2, message_id);
    sqlite3_bind_int64(st, 3, actor_id);
    sqlite3_bind_text(st, 4, source, -1, SQLITE_STATIC);
    images.clear();
    bool found = false;
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        found = true;
        if (sqlite3_column_type(st, 0) == SQLITE_NULL) continue;
        ReviewImage image;
        image.id = sqlite3_column_int64(st, 0);
        image.mime = colText(st, 1);
        image.annotations = json::parse(colText(st, 2), nullptr, false);
        if (read_bytes && sqlite3_column_bytes(st, 3) > 0)
            image.bytes.assign(static_cast<const char*>(sqlite3_column_blob(st, 3)), sqlite3_column_bytes(st, 3));
        images.push_back(std::move(image));
    }
    sqlite3_finalize(st);
    return found && rc == SQLITE_DONE;
}

bool AdminDb::pluginIdeMessageAttachmentGet(long long project_id, long long message_id, long long attachment_id,
                                            long long viewer_user_id, bool manager, std::string& mime,
                                            std::string& bytes) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT p.owner_user_id,a.mime,a.image FROM plugin_ide_projects p JOIN plugin_ide_messages m ON m.project_id=p.id JOIN plugin_ide_message_attachments a ON a.message_id=m.id WHERE p.id=? AND m.id=? AND a.id=?", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, project_id); sqlite3_bind_int64(st, 2, message_id); sqlite3_bind_int64(st, 3, attachment_id);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); return false; }
    const long long owner = sqlite3_column_int64(st, 0);
    if (!manager && owner != viewer_user_id) { sqlite3_finalize(st); return false; }
    const char* m = (const char*)sqlite3_column_text(st, 1); const void* blob = sqlite3_column_blob(st, 2); const int n = sqlite3_column_bytes(st, 2);
    mime = m ? m : ""; bytes.assign(blob ? (const char*)blob : "", blob ? n : 0);
    sqlite3_finalize(st); return !mime.empty() && !bytes.empty();
}

bool AdminDb::pluginIdeEventCount(long long project_id, long long& out) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM plugin_ide_events WHERE project_id=?", -1, &st,
                           nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, project_id);
    out = 0;
    if (sqlite3_step(st) == SQLITE_ROW) out = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return true;
}

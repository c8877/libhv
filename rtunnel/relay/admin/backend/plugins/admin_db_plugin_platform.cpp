// 插件开放平台 DB 层：开发者/档案/版本状态/评论/指标/字典/推荐位。
// 所有方法内部持有 AdminDb::mu_，SQL 直接走 db_；事务只在本文件内开启。
#include "core/admin_db.hpp"
#include "core/db_stmt.hpp"

#include "plugins/plugin_meta.hpp"

#include "common/sha256.hpp"
#include "common/token_util.hpp"
#include "cpputil/json.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <unistd.h>

using nlohmann::json;

namespace {

bool execRaw(sqlite3* db, const std::string& sql) {
    return sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

std::string utcDay(int offset_days) {
    time_t t = time(nullptr) + (time_t)offset_days * 86400;
    struct tm tmv {};
    gmtime_r(&t, &tmv);
    char buf[16];
    strftime(buf, sizeof buf, "%Y-%m-%d", &tmv);
    return buf;
}

int cmpPart(const std::string& a, const std::string& b) {
    bool na = !a.empty() && std::all_of(a.begin(), a.end(), ::isdigit);
    bool nb = !b.empty() && std::all_of(b.begin(), b.end(), ::isdigit);
    if (na && nb) {
        long long x = atoll(a.c_str()), y = atoll(b.c_str());
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    return a < b ? -1 : (a > b ? 1 : 0);
}

int cmpVer(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        size_t ia = i, jb = j;
        while (i < a.size() && !strchr("._-+", a[i])) ++i;
        while (j < b.size() && !strchr("._-+", b[j])) ++j;
        int c = cmpPart(a.substr(ia, i - ia), b.substr(jb, j - jb));
        if (c != 0) return c;
        if (i < a.size()) ++i;
        if (j < b.size()) ++j;
    }
    return 0;
}

std::string jstr(sqlite3_stmt* st, int col) { return dbColText(st, col); }

// 汇总版本状态，回填 plugin_profiles.state/latest_version/updated_ms。
bool recomputeProfile(sqlite3* db, const std::string& kind, const std::string& id, long long now_ms) {
    int pub = 0, pend = 0, rej = 0, unlist = 0, dep = 0;
    std::string best;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT version,state FROM plugin_versions WHERE kind=? AND plugin_id=?",
                           -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
        std::string ver = jstr(st, 0), state = jstr(st, 1);
        if (state == "published") { pub++; if (best.empty() || cmpVer(ver, best) > 0) best = ver; }
        else if (state == "unlisted") { unlist++; if (best.empty() || cmpVer(ver, best) > 0) best = ver; }
        else if (state == "deprecated") { dep++; if (best.empty() || cmpVer(ver, best) > 0) best = ver; }
        else if (state == "pending") pend++;
        else if (state == "rejected") rej++;
    }
    sqlite3_finalize(st);
    std::string state = "pending";
    if (pub > 0) state = "published";
    else if (dep > 0) state = "deprecated";
    else if (unlist > 0) state = "unlisted";
    else if (pend > 0) state = "pending";
    else if (rej > 0) state = "rejected";
    st = nullptr;
    if (sqlite3_prepare_v2(db,
            "UPDATE plugin_profiles SET state=?, latest_version=?, updated_ms=? WHERE kind=? AND plugin_id=?",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, state.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, best.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, now_ms);
    sqlite3_bind_text(st, 4, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, id.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

// 重新计算 plugin_tags.usage_count（只统计已发布/下架/废弃档案）。
bool syncTagUsage(sqlite3* db) {
    std::map<std::string, int> uses;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT tags_json FROM plugin_profiles WHERE state IN ('published','unlisted','deprecated')",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        json arr = json::parse(jstr(st, 0), nullptr, false);
        if (!arr.is_array()) continue;
        for (auto& t : arr)
            if (t.is_string()) uses[t.get<std::string>()]++;
    }
    sqlite3_finalize(st);
    for (auto& kv : uses) {
        if (sqlite3_prepare_v2(db, "INSERT OR IGNORE INTO plugin_tags(tag,display) VALUES(?,?)", -1, &st,
                               nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(st, 1, kv.first.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, kv.first.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT tag FROM plugin_tags", -1, &st, nullptr) != SQLITE_OK) return false;
    std::vector<std::string> tags;
    while (sqlite3_step(st) == SQLITE_ROW) tags.push_back(jstr(st, 0));
    sqlite3_finalize(st);
    for (auto& tag : tags) {
        st = nullptr;
        if (sqlite3_prepare_v2(db, "UPDATE plugin_tags SET usage_count=? WHERE tag=?", -1, &st, nullptr) !=
            SQLITE_OK)
            return false;
        sqlite3_bind_int(st, 1, uses.count(tag) ? uses[tag] : 0);
        sqlite3_bind_text(st, 2, tag.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    return true;
}

// 重算某插件评分聚合（只统计 visible 评论）。
bool recalcRatingStats(sqlite3* db, const std::string& kind, const std::string& id) {
    int cnt = 0, sum = 0;
    int hist[5] = {0, 0, 0, 0, 0};
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT COUNT(*), COALESCE(SUM(score),0) FROM plugin_reviews"
            " WHERE kind=? AND plugin_id=? AND status='visible'",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) {
        cnt = (int)sqlite3_column_int64(st, 0);
        sum = (int)sqlite3_column_int64(st, 1);
    }
    sqlite3_finalize(st);
    st = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT score,COUNT(*) FROM plugin_reviews WHERE kind=? AND plugin_id=? AND status='visible'"
            " GROUP BY score",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
        int sc = (int)sqlite3_column_int(st, 0);
        if (sc >= 1 && sc <= 5) hist[sc - 1] = (int)sqlite3_column_int(st, 1);
    }
    sqlite3_finalize(st);
    double avg = cnt > 0 ? (double)sum / (double)cnt : 0.0;
    json ja = json::array();
    for (int i = 0; i < 5; ++i) ja.push_back(hist[i]);
    st = nullptr;
    if (sqlite3_prepare_v2(db,
            "INSERT INTO plugin_stats(kind,plugin_id,rating_sum,rating_count,rating_avg,ratings_json,review_count)"
            " VALUES(?,?,?,?,?,?,?) ON CONFLICT(kind,plugin_id) DO UPDATE SET"
            " rating_sum=excluded.rating_sum, rating_count=excluded.rating_count,"
            " rating_avg=excluded.rating_avg, ratings_json=excluded.ratings_json,"
            " review_count=excluded.review_count",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, sum);
    sqlite3_bind_int(st, 4, cnt);
    sqlite3_bind_double(st, 5, avg);
    std::string js = ja.dump();
    sqlite3_bind_text(st, 6, js.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 7, cnt);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool ensureStats(sqlite3* db, const std::string& kind, const std::string& id) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "INSERT OR IGNORE INTO plugin_stats(kind,plugin_id) VALUES(?,?)", -1, &st,
                           nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool bindTextStmt(sqlite3_stmt* st, int idx, const std::string& s) {
    return sqlite3_bind_text(st, idx, s.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
}

long long officialDevId(sqlite3* db) {
    sqlite3_stmt* st = nullptr;
    long long id = 0;
    if (sqlite3_prepare_v2(db, "SELECT id FROM plugin_developers WHERE devkey='official'", -1, &st,
                           nullptr) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) id = sqlite3_column_int64(st, 0);
    }
    sqlite3_finalize(st);
    return id;
}

} // namespace

bool AdminDb::pluginPlatformSeed(std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!exec("BEGIN", err)) return false;
    auto finish = [&](bool ok) {
        if (ok) exec("COMMIT", err);
        else exec("ROLLBACK", err);
        return ok;
    };
    // official 开发者
    {
        long long oid = officialDevId(db_);
        if (oid <= 0) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "INSERT INTO plugin_developers(devkey,name,bio,status,verified,auto_publish,"
                    " owner_user_id,created_ms,updated_ms,verified_ms)"
                    " VALUES('official','官方','平台官方插件', 'active',1,1,0,?,?,?)",
                    -1, &st, nullptr) != SQLITE_OK)
                return finish(false);
            long long now = nowMs();
            sqlite3_bind_int64(st, 1, now);
            sqlite3_bind_int64(st, 2, now);
            sqlite3_bind_int64(st, 3, now);
            bool ok = sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
            if (!ok) return finish(false);
        }
    }
    for (size_t i = 0; i < pluginplatform::defaultTypes().size(); ++i) {
        auto& t = pluginplatform::defaultTypes()[i];
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO plugin_types(key,name,description,sort,enabled) VALUES(?,?,?,?,1)",
                -1, &st, nullptr) != SQLITE_OK)
            return finish(false);
        sqlite3_bind_text(st, 1, t.key, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, t.name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, t.desc, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 4, (int)i * 10);
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) return finish(false);
    }
    for (size_t i = 0; i < pluginplatform::defaultCategories().size(); ++i) {
        auto& c = pluginplatform::defaultCategories()[i];
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO plugin_categories(key,type_key,name,description,sort,enabled)"
                " VALUES(?,?,?,'',?,1)",
                -1, &st, nullptr) != SQLITE_OK)
            return finish(false);
        sqlite3_bind_text(st, 1, c.key, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, c.type, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, c.name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 4, (int)i * 10);
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) return finish(false);
    }
    // 清理没有任何版本的历史空档案（删除最后一个版本留下的孤儿，避免开发者 plugin_count/详情残留）
    if (!exec("DELETE FROM plugin_stats WHERE NOT EXISTS (SELECT 1 FROM plugin_versions v"
              " WHERE v.kind=plugin_stats.kind AND v.plugin_id=plugin_stats.plugin_id);"
              "DELETE FROM plugin_reviews WHERE NOT EXISTS (SELECT 1 FROM plugin_versions v"
              " WHERE v.kind=plugin_reviews.kind AND v.plugin_id=plugin_reviews.plugin_id);"
              "DELETE FROM plugin_recommendations WHERE NOT EXISTS (SELECT 1 FROM plugin_versions v"
              " WHERE v.kind=plugin_recommendations.kind AND v.plugin_id=plugin_recommendations.plugin_id);"
              "DELETE FROM plugin_metric_daily WHERE NOT EXISTS (SELECT 1 FROM plugin_versions v"
              " WHERE v.kind=plugin_metric_daily.kind AND v.plugin_id=plugin_metric_daily.plugin_id);"
              "DELETE FROM plugin_profiles WHERE NOT EXISTS (SELECT 1 FROM plugin_versions v"
              " WHERE v.kind=plugin_profiles.kind AND v.plugin_id=plugin_profiles.plugin_id);",
              err))
        return finish(false);
    return finish(true);
}

bool AdminDb::pluginTaxonomyJson(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    json out;
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT key,name,description,sort,enabled FROM plugin_types ORDER BY sort,key", -1, &st,
                nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            arr.push_back(json{{"key", jstr(st, 0)}, {"name", jstr(st, 1)}, {"description", jstr(st, 2)},
                               {"sort", (int)sqlite3_column_int(st, 3)},
                               {"enabled", sqlite3_column_int(st, 4) != 0}});
        }
        sqlite3_finalize(st);
        out["types"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT key,type_key,name,description,sort,enabled FROM plugin_categories ORDER BY sort,key",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            arr.push_back(json{{"key", jstr(st, 0)}, {"type_key", jstr(st, 1)}, {"name", jstr(st, 2)},
                               {"description", jstr(st, 3)}, {"sort", (int)sqlite3_column_int(st, 4)},
                               {"enabled", sqlite3_column_int(st, 5) != 0}});
        }
        sqlite3_finalize(st);
        out["categories"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT tag,display,usage_count FROM plugin_tags ORDER BY usage_count DESC,tag", -1, &st,
                nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            arr.push_back(json{{"tag", jstr(st, 0)}, {"display", jstr(st, 1)},
                               {"usage_count", (int)sqlite3_column_int(st, 2)}});
        }
        sqlite3_finalize(st);
        out["tags"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT alias,tag FROM plugin_tag_aliases ORDER BY alias", -1, &st,
                               nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW)
            arr.push_back(json{{"alias", jstr(st, 0)}, {"tag", jstr(st, 1)}});
        sqlite3_finalize(st);
        out["aliases"] = arr;
    }
    json_out = out.dump();
    return true;
}

bool AdminDb::pluginTaxonomyUpsertType(const std::string& key, const std::string& name,
                                       const std::string& desc, int sort, int enabled, std::string& err) {
    if (key.empty() || key.size() > 32 || name.empty()) {
        err = "类型 key/name 不能为空（key<=32）";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_types(key,name,description,sort,enabled) VALUES(?,?,?,?,?)"
            " ON CONFLICT(key) DO UPDATE SET name=excluded.name, description=excluded.description,"
            " sort=excluded.sort, enabled=excluded.enabled",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "写类型失败";
        return false;
    }
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, desc.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 4, sort);
    sqlite3_bind_int(st, 5, enabled ? 1 : 0);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = "写类型失败";
    return ok;
}

bool AdminDb::pluginTaxonomyUpsertCategory(const std::string& key, const std::string& type_key,
                                           const std::string& name, const std::string& desc,
                                           int sort, int enabled, std::string& err) {
    if (key.empty() || key.size() > 32 || name.empty() || type_key.empty()) {
        err = "分类 key/type_key/name 不能为空";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    {
        sqlite3_stmt* c = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT 1 FROM plugin_types WHERE key=?", -1, &c, nullptr) != SQLITE_OK) {
            err = "查询类型失败";
            return false;
        }
        sqlite3_bind_text(c, 1, type_key.c_str(), -1, SQLITE_TRANSIENT);
        bool found = sqlite3_step(c) == SQLITE_ROW;
        sqlite3_finalize(c);
        if (!found) {
            err = "所属类型不存在: " + type_key;
            return false;
        }
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_categories(key,type_key,name,description,sort,enabled) VALUES(?,?,?,?,?,?)"
            " ON CONFLICT(key) DO UPDATE SET type_key=excluded.type_key, name=excluded.name,"
            " description=excluded.description, sort=excluded.sort, enabled=excluded.enabled",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "写分类失败";
        return false;
    }
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, type_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, desc.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 5, sort);
    sqlite3_bind_int(st, 6, enabled ? 1 : 0);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = "写分类失败";
    return ok;
}

bool AdminDb::pluginTagAliasAdd(const std::string& alias, const std::string& tag, std::string& err) {
    if (alias.empty() || tag.empty() || alias == tag) {
        err = "别名与目标标签不合法";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "INSERT OR IGNORE INTO plugin_tags(tag,display) VALUES(?,?)", -1, &st,
                           nullptr) != SQLITE_OK) {
        err = "写标签失败";
        return false;
    }
    sqlite3_bind_text(st, 1, tag.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, tag.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
    st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_tag_aliases(alias,tag) VALUES(?,?)"
            " ON CONFLICT(alias) DO UPDATE SET tag=excluded.tag",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "写标签别名失败";
        return false;
    }
    sqlite3_bind_text(st, 1, alias.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, tag.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = "写标签别名失败";
    return ok;
}

bool AdminDb::pluginTagAliasDelete(const std::string& alias, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM plugin_tag_aliases WHERE alias=?", -1, &st, nullptr) !=
            SQLITE_OK ||
        !bindTextStmt(st, 1, alias)) {
        sqlite3_finalize(st);
        err = "删除别名失败";
        return false;
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) { err = "删除别名失败"; return false; }
    if (n == 0) { err = "别名不存在"; return false; }
    return true;
}

bool AdminDb::pluginTagMerge(const std::string& from, const std::string& to, std::string& err) {
    if (from.empty() || to.empty() || from == to) {
        err = "合并标签不合法";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (!exec("BEGIN", err)) return false;
    auto finish = [&](bool ok) {
        if (ok) exec("COMMIT", err);
        else exec("ROLLBACK", err);
        return ok;
    };
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "INSERT OR IGNORE INTO plugin_tags(tag,display) VALUES(?,?)", -1, &st,
                               nullptr) != SQLITE_OK)
            return finish(false);
        sqlite3_bind_text(st, 1, to.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, to.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    // 更新所有 profiles.tags_json
    std::vector<std::pair<std::string, std::string>> rows;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT kind,plugin_id,tags_json FROM plugin_profiles", -1, &st,
                               nullptr) != SQLITE_OK)
            return finish(false);
        while (sqlite3_step(st) == SQLITE_ROW)
            rows.emplace_back(jstr(st, 0) + "\x1f" + jstr(st, 1), jstr(st, 2));
        sqlite3_finalize(st);
    }
    for (auto& r : rows) {
        json arr = json::parse(r.second, nullptr, false);
        if (!arr.is_array()) continue;
        json out = json::array();
        std::set<std::string> seen;
        bool changed = false;
        for (auto& x : arr) {
            if (!x.is_string()) continue;
            std::string t = x.get<std::string>();
            if (t == from) { t = to; changed = true; }
            if (seen.insert(t).second) out.push_back(t);
        }
        if (!changed) continue;
        size_t sep = r.first.find('\x1f');
        std::string kind = r.first.substr(0, sep), id = r.first.substr(sep + 1);
        sqlite3_stmt* u = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE plugin_profiles SET tags_json=? WHERE kind=? AND plugin_id=?",
                               -1, &u, nullptr) != SQLITE_OK)
            return finish(false);
        std::string js = out.dump();
        sqlite3_bind_text(u, 1, js.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(u, 2, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(u, 3, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(u);
        sqlite3_finalize(u);
    }
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "UPDATE plugin_tag_aliases SET tag=? WHERE tag=?", -1, &st, nullptr) ==
            SQLITE_OK) {
            sqlite3_bind_text(st, 1, to.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, from.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO plugin_tag_aliases(alias,tag) VALUES(?,?)"
                " ON CONFLICT(alias) DO UPDATE SET tag=excluded.tag",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, from.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, to.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
        st = nullptr;
        if (sqlite3_prepare_v2(db_, "DELETE FROM plugin_tags WHERE tag=?", -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, from.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
    }
    if (!syncTagUsage(db_)) return finish(false);
    return finish(true);
}

bool AdminDb::pluginTagAliasesJson(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    json arr = json::array();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT alias,tag FROM plugin_tag_aliases ORDER BY alias", -1, &st,
                           nullptr) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW)
        arr.push_back(json{{"alias", jstr(st, 0)}, {"tag", jstr(st, 1)}});
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

// ---------------------------------------------------------------- 开发者

bool AdminDb::pluginDevList(const std::string& q, long long member_user_id, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql =
        "SELECT d.id,d.devkey,d.name,d.bio,d.contact,d.homepage,d.status,d.verified,d.auto_publish,"
        " d.owner_user_id,d.created_ms,d.updated_ms,d.verified_ms,"
        " (SELECT COUNT(*) FROM plugin_profiles p WHERE p.developer_id=d.id)"
        " FROM plugin_developers d WHERE 1=1";
    if (!q.empty()) sql += " AND (d.devkey LIKE ? OR d.name LIKE ?)";
    if (member_user_id > 0)
        sql += " AND EXISTS(SELECT 1 FROM plugin_developer_members m WHERE m.developer_id=d.id AND m.user_id=?)";
    sql += " ORDER BY d.id";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = 1;
    std::string like = "%" + q + "%";
    if (!q.empty()) {
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, idx++, like.c_str(), -1, SQLITE_TRANSIENT);
    }
    if (member_user_id > 0) sqlite3_bind_int64(st, idx++, member_user_id);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        items.push_back(json{{"id", sqlite3_column_int64(st, 0)}, {"devkey", jstr(st, 1)},
                             {"name", jstr(st, 2)}, {"bio", jstr(st, 3)}, {"contact", jstr(st, 4)},
                             {"homepage", jstr(st, 5)}, {"status", jstr(st, 6)},
                             {"verified", sqlite3_column_int(st, 7) != 0},
                             {"auto_publish", sqlite3_column_int(st, 8) != 0},
                             {"owner_user_id", sqlite3_column_int64(st, 9)},
                             {"created_ms", sqlite3_column_int64(st, 10)},
                             {"updated_ms", sqlite3_column_int64(st, 11)},
                             {"plugin_count", (int)sqlite3_column_int(st, 13)}});
    }
    sqlite3_finalize(st);
    json_out = json{{"items", items}, {"total", items.size()}}.dump();
    return true;
}

bool AdminDb::pluginDevCreate(const std::string& devkey, const std::string& name, const std::string& bio,
                              const std::string& contact, const std::string& homepage,
                              long long owner_user_id, long long& out_id, std::string& err) {
    if (!pluginplatform::validDevkey(devkey)) {
        err = "devkey 不合法（2-24 位小写字母开头，a-z0-9-）";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (!exec("BEGIN", err)) return false;
    long long now = nowMs();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_developers(devkey,name,bio,contact,homepage,status,verified,auto_publish,"
            " owner_user_id,created_ms,updated_ms)"
            " VALUES(?,?,?,?,?,'active',0,0,?,?,?)",
            -1, &st, nullptr) != SQLITE_OK) {
        exec("ROLLBACK", err);
        err = "创建开发者失败";
        return false;
    }
    sqlite3_bind_text(st, 1, devkey.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, bio.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, contact.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, homepage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, owner_user_id);
    sqlite3_bind_int64(st, 7, now);
    sqlite3_bind_int64(st, 8, now);
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        exec("ROLLBACK", err);
        err = (rc == SQLITE_CONSTRAINT) ? "devkey 已存在" : "创建开发者失败";
        return false;
    }
    long long did = sqlite3_last_insert_rowid(db_);
    if (owner_user_id > 0) {
        st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO plugin_developer_members(developer_id,user_id,role,created_ms)"
                " VALUES(?,?,'owner',?)",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, did);
            sqlite3_bind_int64(st, 2, owner_user_id);
            sqlite3_bind_int64(st, 3, now);
            sqlite3_step(st);
        }
        sqlite3_finalize(st);
    }
    if (!exec("COMMIT", err)) return false;
    out_id = did;
    return true;
}

bool AdminDb::pluginDevGet(long long id, std::string& json_out, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    json j;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT id,devkey,name,bio,contact,homepage,status,verified,auto_publish,owner_user_id,"
                " created_ms,updated_ms,verified_ms FROM plugin_developers WHERE id=?",
                -1, &st, nullptr) != SQLITE_OK) {
            err = "查询开发者失败";
            return false;
        }
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) != SQLITE_ROW) {
            sqlite3_finalize(st);
            err = "开发者不存在";
            return false;
        }
        j = json{{"id", sqlite3_column_int64(st, 0)}, {"devkey", jstr(st, 1)}, {"name", jstr(st, 2)},
                 {"bio", jstr(st, 3)}, {"contact", jstr(st, 4)}, {"homepage", jstr(st, 5)},
                 {"status", jstr(st, 6)}, {"verified", sqlite3_column_int(st, 7) != 0},
                 {"auto_publish", sqlite3_column_int(st, 8) != 0},
                 {"owner_user_id", sqlite3_column_int64(st, 9)},
                 {"created_ms", sqlite3_column_int64(st, 10)},
                 {"updated_ms", sqlite3_column_int64(st, 11)},
                 {"verified_ms", sqlite3_column_int64(st, 12)}};
        sqlite3_finalize(st);
    }
    {
        json members = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT m.user_id,COALESCE(u.username,''),m.role FROM plugin_developer_members m"
                " LEFT JOIN users u ON u.id=m.user_id WHERE m.developer_id=? ORDER BY m.user_id",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            while (sqlite3_step(st) == SQLITE_ROW) {
                members.push_back(json{{"user_id", sqlite3_column_int64(st, 0)},
                                       {"username", jstr(st, 1)}, {"role", jstr(st, 2)}});
            }
        }
        sqlite3_finalize(st);
        j["members"] = members;
    }
    {
        json plugins = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT p.kind,p.plugin_id,p.state,p.latest_version,"
                " COALESCE(s.download_count,0),COALESCE(s.rating_avg,0),COALESCE(s.rating_count,0)"
                " FROM plugin_profiles p LEFT JOIN plugin_stats s ON s.kind=p.kind AND s.plugin_id=p.plugin_id"
                " WHERE p.developer_id=? ORDER BY p.kind,p.plugin_id",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            while (sqlite3_step(st) == SQLITE_ROW) {
                plugins.push_back(json{{"kind", jstr(st, 0)}, {"id", jstr(st, 1)}, {"state", jstr(st, 2)},
                                       {"latest_version", jstr(st, 3)},
                                       {"download_count", sqlite3_column_int64(st, 4)},
                                       {"rating_avg", sqlite3_column_double(st, 5)},
                                       {"rating_count", sqlite3_column_int64(st, 6)}});
            }
        }
        sqlite3_finalize(st);
        j["plugins"] = plugins;
    }
    json_out = j.dump();
    return true;
}

bool AdminDb::pluginDevGetByDevkey(const std::string& devkey, long long& out_id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT id FROM plugin_developers WHERE devkey=?", -1, &st, nullptr) !=
        SQLITE_OK) {
        err = "查询开发者失败";
        return false;
    }
    sqlite3_bind_text(st, 1, devkey.c_str(), -1, SQLITE_TRANSIENT);
    bool found = sqlite3_step(st) == SQLITE_ROW;
    if (found) out_id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (!found) {
        err = "开发者不存在: " + devkey;
        return false;
    }
    return true;
}

bool AdminDb::pluginDevInfo(long long id, std::string& devkey, long long& owner_user_id, int& verified,
                            int& auto_publish, std::string& status, std::string& name, std::string& bio,
                            std::string& contact, std::string& homepage, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT devkey,owner_user_id,verified,auto_publish,status,name,bio,contact,homepage"
            " FROM plugin_developers WHERE id=?",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "查询开发者失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    if (sqlite3_step(st) != SQLITE_ROW) {
        sqlite3_finalize(st);
        err = "开发者不存在";
        return false;
    }
    devkey = jstr(st, 0);
    owner_user_id = sqlite3_column_int64(st, 1);
    verified = sqlite3_column_int(st, 2);
    auto_publish = sqlite3_column_int(st, 3);
    status = jstr(st, 4);
    name = jstr(st, 5);
    bio = jstr(st, 6);
    contact = jstr(st, 7);
    homepage = jstr(st, 8);
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginDevUpdate(long long id, const std::string& name, const std::string& bio,
                              const std::string& contact, const std::string& homepage,
                              const std::string& status, int verified, int auto_publish,
                              std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    long long now = nowMs();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "UPDATE plugin_developers SET name=?,bio=?,contact=?,homepage=?,status=?,verified=?,"
            " auto_publish=?,updated_ms=?,verified_ms=CASE WHEN ?=1 AND verified=0 THEN ? ELSE verified_ms END"
            " WHERE id=?",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "更新开发者失败";
        return false;
    }
    sqlite3_bind_text(st, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, bio.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, contact.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, homepage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 6, verified ? 1 : 0);
    sqlite3_bind_int(st, 7, auto_publish ? 1 : 0);
    sqlite3_bind_int64(st, 8, now);
    sqlite3_bind_int(st, 9, verified ? 1 : 0);
    sqlite3_bind_int64(st, 10, now);
    sqlite3_bind_int64(st, 11, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) { err = "更新开发者失败"; return false; }
    if (n == 0) { err = "开发者不存在"; return false; }
    return true;
}

bool AdminDb::pluginDevMemberRole(long long dev_id, long long user_id, std::string& role,
                                  std::string& err) {
    role.clear();
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT role FROM plugin_developer_members WHERE developer_id=? AND user_id=?",
                           -1, &st, nullptr) != SQLITE_OK) {
        err = "查询成员失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, dev_id);
    sqlite3_bind_int64(st, 2, user_id);
    if (sqlite3_step(st) == SQLITE_ROW) role = jstr(st, 0);
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginDevMembershipList(long long user_id, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    json arr = json::array();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT m.developer_id,d.devkey,m.role FROM plugin_developer_members m"
            " JOIN plugin_developers d ON d.id=m.developer_id WHERE m.user_id=? ORDER BY m.developer_id",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, user_id);
    while (sqlite3_step(st) == SQLITE_ROW) {
        arr.push_back(json{{"developer_id", sqlite3_column_int64(st, 0)}, {"devkey", jstr(st, 1)},
                           {"role", jstr(st, 2)}});
    }
    sqlite3_finalize(st);
    json_out = arr.dump();
    return true;
}

bool AdminDb::pluginDevAddMember(long long dev_id, long long user_id, const std::string& role,
                                 std::string& err) {
    if (role != "owner" && role != "member") {
        err = "成员角色只能是 owner/member";
        return false;
    }
    if (user_id <= 0) {
        err = "user_id 不合法";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT 1 FROM plugin_developers WHERE id=?", -1, &st, nullptr) !=
            SQLITE_OK) {
            err = "查询开发者失败";
            return false;
        }
        sqlite3_bind_int64(st, 1, dev_id);
        bool found = sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
        if (!found) { err = "开发者不存在"; return false; }
    }
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT 1 FROM users WHERE id=?", -1, &st, nullptr) != SQLITE_OK) {
            err = "查询账号失败";
            return false;
        }
        sqlite3_bind_int64(st, 1, user_id);
        bool found = sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
        if (!found) { err = "账号不存在"; return false; }
    }
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_developer_members(developer_id,user_id,role,created_ms) VALUES(?,?,?,?)"
            " ON CONFLICT(developer_id,user_id) DO UPDATE SET role=excluded.role",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "添加成员失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, dev_id);
    sqlite3_bind_int64(st, 2, user_id);
    sqlite3_bind_text(st, 3, role.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, nowMs());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) err = "添加成员失败";
    return ok;
}

bool AdminDb::pluginDevRemoveMember(long long dev_id, long long user_id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM plugin_developer_members WHERE developer_id=? AND user_id=?", -1, &st,
            nullptr) != SQLITE_OK) {
        err = "移除成员失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, dev_id);
    sqlite3_bind_int64(st, 2, user_id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) { err = "移除成员失败"; return false; }
    if (n == 0) { err = "成员不存在"; return false; }
    return true;
}

bool AdminDb::pluginDevOwnerCount(long long dev_id, int& n, std::string& err) {
    n = 0;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT COUNT(*) FROM plugin_developer_members WHERE developer_id=? AND role='owner'", -1,
            &st, nullptr) != SQLITE_OK) {
        err = "查询成员失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, dev_id);
    if (sqlite3_step(st) == SQLITE_ROW) n = (int)sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return true;
}

// ---------------------------------------------------------------- 版本与档案

bool AdminDb::pluginVersionState(const std::string& kind, const std::string& id,
                                 const std::string& version, const std::string& arch,
                                 std::string& state) {
    state.clear();
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT state FROM plugin_versions WHERE kind=? AND plugin_id=? AND version=? AND arch=?",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, version.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, arch.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) state = jstr(st, 0);
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginVersionMaxPublished(const std::string& kind, const std::string& id,
                                        std::string& version) {
    version.clear();
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT version FROM plugin_versions WHERE kind=? AND plugin_id=? AND state='published'",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
        std::string v = jstr(st, 0);
        if (version.empty() || cmpVer(v, version) > 0) version = v;
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginVersionMaxPublishedChangelog(const std::string& kind, const std::string& id,
                                                std::string& changelog) {
    changelog.clear();
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "SELECT version,changelog FROM plugin_versions WHERE kind=? AND plugin_id=? AND state='published'",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    std::string best;
    while (sqlite3_step(st) == SQLITE_ROW) {
        std::string v = jstr(st, 0);
        if (best.empty() || cmpVer(v, best) > 0) {
            best = v;
            changelog = jstr(st, 1);
        }
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginProfileOwner(const std::string& kind, const std::string& id,
                                 long long& developer_id, bool& exists) {
    developer_id = 0;
    exists = false;
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT developer_id FROM plugin_profiles WHERE kind=? AND plugin_id=?",
                           -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) {
        exists = true;
        developer_id = sqlite3_column_int64(st, 0);
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginVersionBackfill(const std::string& kind, const std::string& id,
                                    const std::string& version, const std::string& arch,
                                    const std::string& name, const std::string& description,
                                    const std::string& changelog, long long mtime_ms, long long size,
                                    const std::string& meta_json) {
    std::lock_guard<std::mutex> lk(mu_);
    long long now = nowMs();
    json meta = meta_json.empty() ? json::object() : json::parse(meta_json, nullptr, false);
    if (!meta.is_object()) meta = json::object();
    const int schema = meta.value("schema", 1);
    const std::string pname = meta.value("name", name);
    const std::string pdesc = meta.value("description", description);
    const std::string pchg = meta.value("changelog", changelog);
    const std::string type = meta.value("type", std::string("tool"));
    const std::string category = meta.value("category", std::string("other"));
    const json tags = (meta.contains("tags") && meta["tags"].is_array()) ? meta["tags"] : json::array();
    const json kws = (meta.contains("keywords") && meta["keywords"].is_array()) ? meta["keywords"]
                                                                               : json::array();
    const std::string license = meta.value("license", std::string());
    const std::string homepage = meta.value("homepage", std::string());
    const std::string repository = meta.value("repository", std::string());
    const std::string tags_json = tags.dump();
    const std::string kw_json = kws.dump();
    long long dev = officialDevId(db_);
    const std::string publisher = meta.value("publisher", std::string());
    if (!publisher.empty() && publisher != "official") {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT id FROM plugin_developers WHERE devkey=?", -1, &st, nullptr) ==
            SQLITE_OK) {
            sqlite3_bind_text(st, 1, publisher.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) dev = sqlite3_column_int64(st, 0);
            sqlite3_finalize(st);
        }
    }
    auto addTags = [&]() {
        for (auto& t : tags) {
            if (!t.is_string()) continue;
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_, "INSERT OR IGNORE INTO plugin_tags(tag,display) VALUES(?,?)", -1,
                                   &st, nullptr) == SQLITE_OK) {
                std::string tag = t.get<std::string>();
                sqlite3_bind_text(st, 1, tag.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, tag.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
            }
            sqlite3_finalize(st);
        }
    };
    bool exists = false;
    int old_schema = 99;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT meta_json FROM plugin_versions WHERE kind=? AND plugin_id=? AND version=? AND arch=?",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, version.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, arch.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                exists = true;
                json om = json::parse(jstr(st, 0), nullptr, false);
                old_schema = om.is_object() ? om.value("schema", 1) : 1;
            }
            sqlite3_finalize(st);
        }
    }
    if (exists) {
        // 已有版本只在仓库 plugin.json 升级到更高 schema 时补全元数据（旧版回填默认 tool/other）。
        if (old_schema >= schema) return false;
        std::string mjs = meta.dump();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "UPDATE plugin_versions SET meta_json=?, changelog=? WHERE kind=? AND plugin_id=? AND "
                "version=? AND arch=?",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(st, 1, mjs.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, pchg.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 5, version.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 6, arch.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
        // 仅在档案仍是旧回填默认值时刷新，避免覆盖新平台写入的开发者资料。
        bool legacy_profile = false;
        st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT type,category,tags_json,keywords_json,license FROM plugin_profiles "
                "WHERE kind=? AND plugin_id=?",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                legacy_profile = std::string(jstr(st, 0)) == "tool" &&
                                 std::string(jstr(st, 1)) == "other" &&
                                 std::string(jstr(st, 2)) == "[]" &&
                                 std::string(jstr(st, 3)) == "[]" &&
                                 std::string(jstr(st, 4)).empty();
            }
            sqlite3_finalize(st);
        }
        if (legacy_profile) {
            st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "UPDATE plugin_profiles SET developer_id=?,type=?,category=?,tags_json=?,"
                    "keywords_json=?,license=?,homepage=?,repository=?,updated_ms=? "
                    "WHERE kind=? AND plugin_id=?",
                    -1, &st, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, dev);
                sqlite3_bind_text(st, 2, type.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 3, category.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 4, tags_json.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 5, kw_json.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 6, license.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 7, homepage.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 8, repository.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 9, now);
                sqlite3_bind_text(st, 10, kind.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 11, id.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
        }
        addTags();
        if (!recomputeProfile(db_, kind, id, now)) return false;
        if (!syncTagUsage(db_)) return false;
        return true;
    }
    {
        std::string mjs = meta.dump();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO plugin_profiles(kind,plugin_id,developer_id,type,category,"
                " tags_json,keywords_json,license,homepage,repository,state,latest_version,created_ms,"
                " updated_ms) VALUES(?,?,?,?,?,?,?,?,?,?,'published',?,?,?)",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, dev);
        sqlite3_bind_text(st, 4, type.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 5, category.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 6, tags_json.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 7, kw_json.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 8, license.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 9, homepage.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 10, repository.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 11, version.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 12, mtime_ms > 0 ? mtime_ms : now);
        sqlite3_bind_int64(st, 13, now);
        sqlite3_step(st);
        sqlite3_finalize(st);
        st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT OR IGNORE INTO plugin_versions(kind,plugin_id,version,arch,state,changelog,"
                "meta_json,size,submitted_ms,published_ms) VALUES(?,?,?,?,'published',?,?,?,?,?)",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, version.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, arch.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 5, pchg.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 6, mjs.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 7, size);
        sqlite3_bind_int64(st, 8, mtime_ms > 0 ? mtime_ms : now);
        sqlite3_bind_int64(st, 9, mtime_ms > 0 ? mtime_ms : now);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    (void)pname;
    (void)pdesc;
    addTags();
    if (!ensureStats(db_, kind, id)) return false;
    if (!recomputeProfile(db_, kind, id, now)) return false;
    if (!syncTagUsage(db_)) return false;
    return true;
}

bool AdminDb::pluginVersionSave(const std::string& kind, const std::string& id,
                                const std::string& version, const std::string& arch,
                                const std::string& state, const json& meta,
                                const std::string& changelog, const std::string& sha256,
                                const std::string& pkg_sha256, const std::string& signature,
                                long long size, long long pkg_size, long long submitted_by,
                                long long developer_id, std::string& err, long long ide_project_id,
                                long long ide_feedback_job_id, const std::string& ide_verification) {
    std::lock_guard<std::mutex> lk(mu_);
    long long now = nowMs();
    if (!exec("BEGIN", err)) return false;
    auto finish = [&](bool ok) {
        if (ok && exec("COMMIT", err)) return true;
        std::string ignored;
        exec("ROLLBACK", ignored);
        return false;
    };
    {
        std::string st0;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT state FROM plugin_versions WHERE kind=? AND plugin_id=? AND version=? AND arch=?",
                -1, &st, nullptr) != SQLITE_OK)
            return finish(false);
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, version.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, arch.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) st0 = jstr(st, 0);
        sqlite3_finalize(st);
        if (st0 == "published") {
            finish(false);
            err = "版本已发布且不可覆盖，请递增版本号: " + version;
            return false;
        }
    }
    std::string tags_json = meta.value("tags", json::array()).dump();
    std::string kw_json = meta.value("keywords", json::array()).dump();
    std::string type = meta.value("type", std::string("tool"));
    std::string category = meta.value("category", std::string("other"));
    std::string license = meta.value("license", std::string());
    std::string homepage = meta.value("homepage", std::string());
    std::string repository = meta.value("repository", std::string());
    {
        long long owner = 0;
        bool exists = false;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT developer_id FROM plugin_profiles WHERE kind=? AND plugin_id=?",
                               -1, &st, nullptr) != SQLITE_OK)
            return finish(false);
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            exists = true;
            owner = sqlite3_column_int64(st, 0);
        }
        sqlite3_finalize(st);
        if (!exists) {
            st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "INSERT INTO plugin_profiles(kind,plugin_id,developer_id,type,category,tags_json,"
                    " keywords_json,license,homepage,repository,state,latest_version,created_ms,updated_ms)"
                    " VALUES(?,?,?,?,?,?,?,?,?,?,'pending','',?,?)",
                    -1, &st, nullptr) != SQLITE_OK)
                return finish(false);
            sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, developer_id);
            sqlite3_bind_text(st, 4, type.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 5, category.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 6, tags_json.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 7, kw_json.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 8, license.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 9, homepage.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 10, repository.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 11, now);
            sqlite3_bind_int64(st, 12, now);
            int rc = sqlite3_step(st);
            sqlite3_finalize(st);
            if (rc != SQLITE_DONE) return finish(false);
        } else {
            if (developer_id > 0 && owner > 0 && owner != developer_id) {
                finish(false);
                err = "插件已归属其他开发者（publisher 不一致）";
                return false;
            }
            st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "UPDATE plugin_profiles SET type=?,category=?,tags_json=?,keywords_json=?,license=?,"
                    " homepage=?,repository=?,developer_id=CASE WHEN developer_id=0 THEN ? ELSE developer_id END,"
                    " updated_ms=? WHERE kind=? AND plugin_id=?",
                    -1, &st, nullptr) != SQLITE_OK)
                return finish(false);
            sqlite3_bind_text(st, 1, type.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, category.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, tags_json.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, kw_json.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 5, license.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 6, homepage.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 7, repository.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 8, developer_id);
            sqlite3_bind_int64(st, 9, now);
            sqlite3_bind_text(st, 10, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 11, id.c_str(), -1, SQLITE_TRANSIENT);
            bool ok = sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
            if (!ok) return finish(false);
        }
    }
    {
        std::string meta_json = meta.dump();
        long long pub_ms = (state == "published") ? now : 0;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "INSERT INTO plugin_versions(kind,plugin_id,version,arch,state,changelog,meta_json,sha256,"
                " pkg_sha256,signature,size,pkg_size,submitted_by,submitted_ms,reviewed_by,reviewed_ms,"
                " reject_reason,published_ms,ide_project_id,ide_feedback_job_id,ide_verification)"
                " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,0,0,'',?,?,?,?)"
                " ON CONFLICT(kind,plugin_id,version,arch) DO UPDATE SET state=excluded.state,"
                " changelog=excluded.changelog, meta_json=excluded.meta_json, sha256=excluded.sha256,"
                " pkg_sha256=excluded.pkg_sha256, signature=excluded.signature, size=excluded.size,"
                " pkg_size=excluded.pkg_size, submitted_by=excluded.submitted_by,"
                " submitted_ms=excluded.submitted_ms, reviewed_by=0, reviewed_ms=0, reject_reason='',"
                " published_ms=excluded.published_ms,ide_project_id=excluded.ide_project_id,"
                " ide_feedback_job_id=excluded.ide_feedback_job_id,ide_verification=excluded.ide_verification",
                -1, &st, nullptr) != SQLITE_OK)
            return finish(false);
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, version.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, arch.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 5, state.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 6, changelog.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 7, meta_json.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 8, sha256.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 9, pkg_sha256.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 10, signature.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 11, size);
        sqlite3_bind_int64(st, 12, pkg_size);
        sqlite3_bind_int64(st, 13, submitted_by);
        sqlite3_bind_int64(st, 14, now);
        sqlite3_bind_int64(st, 15, pub_ms);
        sqlite3_bind_int64(st, 16, ide_project_id);
        sqlite3_bind_int64(st, 17, ide_feedback_job_id);
        sqlite3_bind_text(st, 18, ide_verification.c_str(), -1, SQLITE_TRANSIENT);
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) return finish(false);
    }
    if (meta.contains("tags") && meta["tags"].is_array()) {
        for (auto& t : meta["tags"]) {
            if (!t.is_string()) continue;
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_, "INSERT OR IGNORE INTO plugin_tags(tag,display) VALUES(?,?)", -1,
                                   &st, nullptr) == SQLITE_OK) {
                std::string tag = t.get<std::string>();
                sqlite3_bind_text(st, 1, tag.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, tag.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
            }
            sqlite3_finalize(st);
        }
    }
    if (!ensureStats(db_, kind, id)) return finish(false);
    if (!recomputeProfile(db_, kind, id, now)) return finish(false);
    if (!syncTagUsage(db_)) return finish(false);
    return finish(true);
}

bool AdminDb::pluginVersionSetState(const std::string& kind, const std::string& id,
                                    const std::string& version, const std::string& arch,
                                    const std::string& new_state, long long reviewer,
                                    const std::string& reason, bool whole_plugin, int& changed,
                                    std::string& err) {
    changed = 0;
    if (new_state == "rejected" && reason.empty()) {
        err = "驳回必须填写原因";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    long long now = nowMs();
    if (!exec("BEGIN", err)) return false;
    auto finish = [&](bool ok) {
        if (ok) exec("COMMIT", err);
        else exec("ROLLBACK", err);
        return ok;
    };
    sqlite3_stmt* st = nullptr;
    std::string sql;
    if (new_state == "rejected") {
        if (version.empty()) {
            finish(false);
            err = "驳回必须指定版本";
            return false;
        }
        sql = "UPDATE plugin_versions SET state='rejected',reviewed_by=?,reviewed_ms=?,reject_reason=?"
              " WHERE kind=? AND plugin_id=? AND version=? AND state='pending'";
        if (!arch.empty()) sql += " AND arch=?";
    } else if (new_state == "published") {
        if (whole_plugin) {
            sql = "UPDATE plugin_versions SET state='published',reviewed_by=?,reviewed_ms=?,"
                  " published_ms=?,reject_reason='' WHERE kind=? AND plugin_id=?"
                  " AND state IN ('unlisted','deprecated')";
        } else {
            if (version.empty()) {
                finish(false);
                err = "发布/通过必须指定版本或整插件";
                return false;
            }
            sql = "UPDATE plugin_versions SET state='published',reviewed_by=?,reviewed_ms=?,"
                  " published_ms=?,reject_reason='' WHERE kind=? AND plugin_id=? AND version=?"
                  " AND state='pending'";
            if (!arch.empty()) sql += " AND arch=?";
        }
    } else if (new_state == "unlisted" || new_state == "deprecated") {
        sql = "UPDATE plugin_versions SET state=?,reviewed_by=?,reviewed_ms=?"
              " WHERE kind=? AND plugin_id=?";
        if (!whole_plugin) {
            if (version.empty()) {
                finish(false);
                err = "下架/废弃必须指定版本或整插件";
                return false;
            }
            sql += " AND version=?";
            if (!arch.empty()) sql += " AND arch=?";
        }
        sql += " AND state IN ('published','unlisted','deprecated')";
    } else {
        finish(false);
        err = "不支持的目标状态";
        return false;
    }
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
        finish(false);
        err = "更新版本状态失败";
        return false;
    }
    int idx = 1;
    if (new_state == "unlisted" || new_state == "deprecated") {
        sqlite3_bind_text(st, idx++, new_state.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, idx++, reviewer);
        sqlite3_bind_int64(st, idx++, now);
    } else {
        sqlite3_bind_int64(st, idx++, reviewer);
        sqlite3_bind_int64(st, idx++, now);
        if (new_state == "published") {
            sqlite3_bind_int64(st, idx++, now);
        } else {
            sqlite3_bind_text(st, idx++, reason.c_str(), -1, SQLITE_TRANSIENT);
        }
    }
    sqlite3_bind_text(st, idx++, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, idx++, id.c_str(), -1, SQLITE_TRANSIENT);
    // 版本参数绑定（按 SQL 中 ? 出现的顺序）
    if (new_state == "rejected") {
        sqlite3_bind_text(st, idx++, version.c_str(), -1, SQLITE_TRANSIENT);
        if (!arch.empty()) sqlite3_bind_text(st, idx++, arch.c_str(), -1, SQLITE_TRANSIENT);
    } else if (new_state == "published") {
        if (!whole_plugin) {
            sqlite3_bind_text(st, idx++, version.c_str(), -1, SQLITE_TRANSIENT);
            if (!arch.empty()) sqlite3_bind_text(st, idx++, arch.c_str(), -1, SQLITE_TRANSIENT);
        }
    } else {
        if (!whole_plugin) {
            sqlite3_bind_text(st, idx++, version.c_str(), -1, SQLITE_TRANSIENT);
            if (!arch.empty()) sqlite3_bind_text(st, idx++, arch.c_str(), -1, SQLITE_TRANSIENT);
        }
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    changed = (int)sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) {
        finish(false);
        err = "更新版本状态失败";
        return false;
    }
    if (changed == 0) {
        finish(false);
        err = "没有可转换的版本状态（可能状态不符或版本不存在）";
        return false;
    }
    if (!recomputeProfile(db_, kind, id, now)) return finish(false);
    if (!syncTagUsage(db_)) return finish(false);
    return finish(true);
}

bool AdminDb::pluginPlatformSnapshot(std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    json out;
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT id,devkey,name,bio,contact,homepage,status,verified,auto_publish,owner_user_id,"
                " created_ms,updated_ms,verified_ms FROM plugin_developers ORDER BY id",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            arr.push_back(json{{"id", sqlite3_column_int64(st, 0)}, {"devkey", jstr(st, 1)},
                               {"name", jstr(st, 2)}, {"bio", jstr(st, 3)}, {"contact", jstr(st, 4)},
                               {"homepage", jstr(st, 5)}, {"status", jstr(st, 6)},
                               {"verified", sqlite3_column_int(st, 7) != 0},
                               {"auto_publish", sqlite3_column_int(st, 8) != 0},
                               {"owner_user_id", sqlite3_column_int64(st, 9)},
                               {"created_ms", sqlite3_column_int64(st, 10)},
                               {"updated_ms", sqlite3_column_int64(st, 11)},
                               {"verified_ms", sqlite3_column_int64(st, 12)}});
        }
        sqlite3_finalize(st);
        out["developers"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT kind,plugin_id,developer_id,type,category,tags_json,keywords_json,license,"
                " homepage,repository,state,featured,latest_version,created_ms,updated_ms"
                " FROM plugin_profiles ORDER BY kind,plugin_id",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            json tags = json::parse(jstr(st, 5), nullptr, false);
            json kw = json::parse(jstr(st, 6), nullptr, false);
            if (!tags.is_array()) tags = json::array();
            if (!kw.is_array()) kw = json::array();
            arr.push_back(json{{"kind", jstr(st, 0)}, {"plugin_id", jstr(st, 1)},
                               {"developer_id", sqlite3_column_int64(st, 2)}, {"type", jstr(st, 3)},
                               {"category", jstr(st, 4)}, {"tags", tags}, {"keywords", kw},
                               {"license", jstr(st, 7)}, {"homepage", jstr(st, 8)},
                               {"repository", jstr(st, 9)}, {"state", jstr(st, 10)},
                               {"featured", sqlite3_column_int(st, 11) != 0},
                               {"latest_version", jstr(st, 12)},
                               {"created_ms", sqlite3_column_int64(st, 13)},
                               {"updated_ms", sqlite3_column_int64(st, 14)}});
        }
        sqlite3_finalize(st);
        out["profiles"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT kind,plugin_id,version,arch,state,changelog,meta_json,sha256,pkg_sha256,"
                " signature,size,pkg_size,submitted_by,submitted_ms,reviewed_by,reviewed_ms,"
                " reject_reason,published_ms FROM plugin_versions ORDER BY kind,plugin_id,version,arch",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            json meta = json::parse(jstr(st, 6), nullptr, false);
            if (meta.is_discarded()) meta = json::object();
            arr.push_back(json{{"kind", jstr(st, 0)}, {"plugin_id", jstr(st, 1)},
                               {"version", jstr(st, 2)}, {"arch", jstr(st, 3)}, {"state", jstr(st, 4)},
                               {"changelog", jstr(st, 5)}, {"meta", meta},
                               {"sha256", jstr(st, 7)}, {"pkg_sha256", jstr(st, 8)},
                               {"signature", jstr(st, 9)}, {"size", sqlite3_column_int64(st, 10)},
                               {"pkg_size", sqlite3_column_int64(st, 11)},
                               {"submitted_by", sqlite3_column_int64(st, 12)},
                               {"submitted_ms", sqlite3_column_int64(st, 13)},
                               {"reviewed_by", sqlite3_column_int64(st, 14)},
                               {"reviewed_ms", sqlite3_column_int64(st, 15)},
                               {"reject_reason", jstr(st, 16)},
                               {"published_ms", sqlite3_column_int64(st, 17)}});
        }
        sqlite3_finalize(st);
        out["versions"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT kind,plugin_id,rating_sum,rating_count,rating_avg,ratings_json,review_count,"
                " download_count,install_count,install_success_count,view_count FROM plugin_stats"
                " ORDER BY kind,plugin_id",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            json hist = json::parse(jstr(st, 5), nullptr, false);
            if (!hist.is_array()) hist = json::array({0, 0, 0, 0, 0});
            arr.push_back(json{{"kind", jstr(st, 0)}, {"plugin_id", jstr(st, 1)},
                               {"rating_sum", sqlite3_column_int64(st, 2)},
                               {"rating_count", sqlite3_column_int64(st, 3)},
                               {"rating_avg", sqlite3_column_double(st, 4)},
                               {"ratings", hist},
                               {"review_count", sqlite3_column_int64(st, 6)},
                               {"download_count", sqlite3_column_int64(st, 7)},
                               {"install_count", sqlite3_column_int64(st, 8)},
                               {"install_success_count", sqlite3_column_int64(st, 9)},
                               {"view_count", sqlite3_column_int64(st, 10)}});
        }
        sqlite3_finalize(st);
        out["stats"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT day,kind,plugin_id,downloads,installs,install_fail,views"
                " FROM plugin_metric_daily ORDER BY day,kind,plugin_id",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            arr.push_back(json{{"day", jstr(st, 0)}, {"kind", jstr(st, 1)}, {"plugin_id", jstr(st, 2)},
                               {"downloads", sqlite3_column_int64(st, 3)},
                               {"installs", sqlite3_column_int64(st, 4)},
                               {"install_fail", sqlite3_column_int64(st, 5)},
                               {"views", sqlite3_column_int64(st, 6)}});
        }
        sqlite3_finalize(st);
        out["metrics"] = arr;
    }
    {
        json arr = json::array();
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT id,slot,kind,plugin_id,sort,start_ms,end_ms,remark,created_by,created_ms"
                " FROM plugin_recommendations ORDER BY slot,sort,id",
                -1, &st, nullptr) != SQLITE_OK)
            return false;
        while (sqlite3_step(st) == SQLITE_ROW) {
            arr.push_back(json{{"id", sqlite3_column_int64(st, 0)}, {"slot", jstr(st, 1)},
                               {"kind", jstr(st, 2)}, {"plugin_id", jstr(st, 3)},
                               {"sort", sqlite3_column_int64(st, 4)},
                               {"start_ms", sqlite3_column_int64(st, 5)},
                               {"end_ms", sqlite3_column_int64(st, 6)}, {"remark", jstr(st, 7)},
                               {"created_by", sqlite3_column_int64(st, 8)},
                               {"created_ms", sqlite3_column_int64(st, 9)}});
        }
        sqlite3_finalize(st);
        out["recommendations"] = arr;
    }
    json_out = out.dump();
    return true;
}

// ---------------------------------------------------------------- 评论/评分

static bool reviewImages(sqlite3* db, const std::string& kind, const std::string& id, long long rid, json& out) {
    DbStmt q(db, "SELECT id,sha256,mime,width,height,annotations_json,size_bytes FROM plugin_review_attachments "
                 "WHERE review_id=? AND active=1 ORDER BY position,id");
    q.b(rid);
    if (!q.ok()) return false;
    out = json::array();
    int rc;
    while ((rc = sqlite3_step(q.get())) == SQLITE_ROW) {
        const auto aid = dbColInt(q.get(), 0);
        out.push_back(json{{"id", aid}, {"sha256", jstr(q.get(), 1)}, {"mime", jstr(q.get(), 2)},
                           {"width", sqlite3_column_int(q.get(), 3)}, {"height", sqlite3_column_int(q.get(), 4)},
                           {"annotations", json::parse(jstr(q.get(), 5), nullptr, false)}, {"size_bytes", dbColInt(q.get(), 6)},
                           {"url", "/api/v1/plugins/" + kind + "/" + id + "/reviews/" +
                                   std::to_string(rid) + "/attachments/" + std::to_string(aid)}});
    }
    return rc == SQLITE_DONE;
}

bool AdminDb::pluginReviewUpsert(const std::string& kind, const std::string& id, long long user_id,
                                 const std::string& username, int score, const std::string& content,
                                 const std::string& version, std::string& err, long long& review_id,
                                 const std::vector<ReviewImage>* images) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!exec("BEGIN", err)) return false;
    auto rollback = [&]() {
        std::string ignored;
        exec("ROLLBACK", ignored);
        if (err.empty()) err = "保存评分失败";
        return false;
    };
    if (score < 1 || score > 5 || content.size() > 1000) {
        err = score < 1 || score > 5 ? "评分必须是 1-5 星" : "评论内容最多 1000 字";
        return rollback();
    }
    const auto now = nowMs();
    {
        DbStmt q(db_, "INSERT INTO plugin_reviews(kind,plugin_id,user_id,username,score,content,version,status,"
                      "created_ms,updated_ms) VALUES(?,?,?,?,?,?,?,'visible',?,?) "
                      "ON CONFLICT(kind,plugin_id,user_id) DO UPDATE SET username=excluded.username,score=excluded.score,"
                      "content=excluded.content,version=excluded.version,updated_ms=MAX(updated_ms+1,excluded.updated_ms)");
        if (!q.b(kind).b(id).b(user_id).b(username).b(score).b(content).b(version).b(now).b(now).done()) return rollback();
    }
    {
        DbStmt q(db_, "SELECT id FROM plugin_reviews WHERE kind=? AND plugin_id=? AND user_id=?");
        if (!q.b(kind).b(id).b(user_id).row()) return rollback();
        review_id = dbColInt(q.get(), 0);
    }
    if (images) {
        json active;
        if (!reviewImages(db_, kind, id, review_id, active)) return rollback();
        std::vector<long long> keep;
        std::set<std::string> hashes;
        long long total = 0;
        for (const auto& image : *images) {
            std::string sha;
            if (image.id > 0) {
                const auto it = std::find_if(active.begin(), active.end(), [&](const json& row) { return row.at("id") == image.id; });
                if (it == active.end()) { err = "截图已变更，请刷新评论"; return rollback(); }
                sha = it->at("sha256").get<std::string>();
                total += it->at("size_bytes").get<long long>();
                if (it->at("annotations") == image.annotations) keep.push_back(image.id);
                else {
                    DbStmt copy(db_, "INSERT INTO plugin_review_attachments(review_id,kind,plugin_id,user_id,sha256,mime,width,height,size_bytes,position,storage_path,thumb_path,annotations_json,created_ms,image) "
                                     "SELECT review_id,kind,plugin_id,user_id,sha256,mime,width,height,size_bytes,position,storage_path,thumb_path,?,?,image FROM plugin_review_attachments WHERE id=?");
                    if (!copy.b(image.annotations.dump()).b(now).b(image.id).done()) return rollback();
                    keep.push_back(sqlite3_last_insert_rowid(db_));
                }
            } else {
                sha = rtutil::sha256Hex(image.bytes);
                total += image.bytes.size();
                DbStmt q(db_, "INSERT INTO plugin_review_attachments(review_id,kind,plugin_id,user_id,sha256,mime,width,height,size_bytes,position,storage_path,thumb_path,annotations_json,created_ms,image) "
                              "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
                if (!q.ok()) return rollback();
                q.b(review_id).b(kind).b(id).b(user_id).b(sha).b(image.mime).b(image.width).b(image.height)
                    .b((long long)image.bytes.size()).b((int)keep.size()).b(std::string()).b(std::string()).b(image.annotations.dump()).b(now);
                if (sqlite3_bind_blob(q.get(), 15, image.bytes.data(), (int)image.bytes.size(), SQLITE_TRANSIENT) != SQLITE_OK || !q.done())
                    return rollback();
                keep.push_back(sqlite3_last_insert_rowid(db_));
            }
            if (!hashes.insert(sha).second) { err = "有重复截图，请移除后提交"; return rollback(); }
            if (total > kReviewTotalBytes) { err = "截图总大小不能超过 16 MiB"; return rollback(); }
        }
        for (size_t pos = 0; pos < keep.size(); ++pos) {
            DbStmt order(db_, "UPDATE plugin_review_attachments SET position=? WHERE id=?");
            if (!order.b((int)pos).b(keep[pos]).done()) return rollback();
        }
        for (const auto& att : active) {
            const long long aid = att.at("id").get<long long>();
            if (std::find(keep.begin(), keep.end(), aid) != keep.end()) continue;
            DbStmt prune(db_, "DELETE FROM plugin_review_attachments WHERE id=?1 AND NOT EXISTS("
                              "SELECT 1 FROM plugin_feedback_analyses f WHERE f.review_id=?2 AND ("
                              "json_extract(f.input_json,'$.attachment_id')=?1 OR EXISTS("
                              "SELECT 1 FROM json_each(f.input_json,'$.attachments') e WHERE json_extract(e.value,'$.id')=?1)))");
            if (!prune.b(aid).b(review_id).done()) return rollback();
            DbStmt retire(db_, "UPDATE plugin_review_attachments SET active=0 WHERE id=?");
            if (!retire.b(aid).done()) return rollback();
        }
    }
    if (!recalcRatingStats(db_, kind, id) || !exec("COMMIT", err)) return rollback();
    return true;
}

bool AdminDb::pluginReviewAttachmentGet(const std::string& kind, const std::string& id, long long review_id,
                                        long long attachment_id, long long viewer_user_id, bool moderate,
                                        bool history_access, std::string& mime, std::string& bytes) {
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "SELECT a.mime,a.image FROM plugin_review_attachments a JOIN plugin_reviews r ON r.id=a.review_id "
                  "WHERE r.kind=? AND r.plugin_id=? AND r.id=? AND a.id=? "
                  "AND ((a.active=1 AND (r.status='visible' OR r.user_id=? OR ?)) OR (? AND (r.status='visible' OR ?)))");
    if (!q.b(kind).b(id).b(review_id).b(attachment_id).b(viewer_user_id).b((int)moderate)
            .b((int)history_access).b((int)moderate).row()) return false;
    mime = jstr(q.get(), 0);
    const auto* data = static_cast<const char*>(sqlite3_column_blob(q.get(), 1));
    if (!data) return false;
    bytes.assign(data, sqlite3_column_bytes(q.get(), 1));
    return true;
}

static bool reviewAnalysisEvidence(sqlite3* db, const std::string& kind, const std::string& id, long long rid, json& input) {
    DbStmt q(db, "SELECT updated_ms,content FROM plugin_reviews WHERE kind=? AND plugin_id=? AND id=? AND status='visible'");
    if (!q.b(kind).b(id).b(rid).row()) return false;
    json attachments;
    if (!reviewImages(db, kind, id, rid, attachments) || attachments.empty()) return false;
    for (auto& att : attachments) {
        if (!att.at("annotations").is_array()) return false;
        att.erase("url");
        att.erase("size_bytes");
    }
    input = json{{"review_id", rid}, {"review_updated_ms", dbColInt(q.get(), 0)}, {"text", jstr(q.get(), 1)},
                 {"attachments", std::move(attachments)}};
    return true;
}

bool AdminDb::pluginReviewAnalysisInput(const std::string& kind, const std::string& id, long long review_id,
                                        json& input, std::vector<ReviewImage>& images) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!reviewAnalysisEvidence(db_, kind, id, review_id, input)) return false;
    for (const auto& att : input.at("attachments")) {
        const long long aid = att.at("id").get<long long>();
        DbStmt q(db_, "SELECT image FROM plugin_review_attachments WHERE id=?");
        if (!q.b(aid).row()) return false;
        const auto* bytes = static_cast<const char*>(sqlite3_column_blob(q.get(), 0));
        if (!bytes) return false;
        ReviewImage image;
        image.id = aid;
        image.mime = att.at("mime").get<std::string>();
        image.bytes.assign(bytes, sqlite3_column_bytes(q.get(), 0));
        if (rtutil::sha256Hex(image.bytes) != att.at("sha256")) return false;
        images.push_back(std::move(image));
    }
    return true;
}

static bool matchesReviewAnalysis(sqlite3* db, const std::string& kind, const std::string& id, long long rid,
                                  long long aid, const json& analyzed, const json& single_evidence, const std::string& sha) {
    json current;
    if (!analyzed.is_object() || !reviewAnalysisEvidence(db, kind, id, rid, current)) return false;
    const auto& attachments = current.at("attachments");
    if (attachments.empty() || attachments.front().at("id") != aid) return false;
    if (analyzed.contains("attachments")) return analyzed == current;
    // A historical single-image result cannot confirm a multi-image review.
    return attachments.size() == 1 && analyzed.value("attachment_id", 0LL) == aid &&
           analyzed.value("sha256", std::string()) == sha && analyzed.value("text", std::string()) == current.at("text") &&
           analyzed.value("red_rectangle_evidence", json::object()) == single_evidence;
}

bool AdminDb::pluginFeedbackAnalysisSave(long long review_id, long long job_id, const std::string& model,
                                          const std::string& status, const json& input, const json& result,
                                          long long finished_ms, long long& analysis_id, std::string& err) {
    if (review_id <= 0 || status.empty() || status.size() > 32) { err = "反馈分析参数不合法"; return false; }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    const char* sql = "INSERT INTO plugin_feedback_analyses(review_id,job_id,model,status,input_json,result_json,created_ms,finished_ms)"
                      " SELECT ?,?,?,?,?,?,?,? WHERE EXISTS(SELECT 1 FROM plugin_reviews WHERE id=?1 AND status='visible')";
    if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) { err = "保存反馈分析失败"; return false; }
    const std::string in = input.dump(), out = result.dump();
    sqlite3_bind_int64(st, 1, review_id); sqlite3_bind_int64(st, 2, job_id);
    sqlite3_bind_text(st, 3, model.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, in.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, out.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 7, nowMs()); sqlite3_bind_int64(st, 8, finished_ms);
    const bool ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db_) == 1;
    if (ok) analysis_id = sqlite3_last_insert_rowid(db_);
    sqlite3_finalize(st);
    if (!ok) err = "保存反馈分析失败";
    return ok;
}

bool AdminDb::pluginReviewAttachmentSave(long long review_id, const std::string& kind, const std::string& id,
                                           long long user_id, const std::string& mime, int width, int height,
                                           const std::string& bytes, const json& annotations,
                                           long long& attachment_id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (bytes.empty() || !annotations.is_array() || annotations.size() > 16) { err = "图片附件参数不合法"; return false; }
    if (!exec("BEGIN", err)) return false;
    auto fail = [&]() { std::string ignored; exec("ROLLBACK", ignored); if (err.empty()) err = "保存图片附件失败"; return false; };
    DbStmt own(db_, "SELECT 1 FROM plugin_reviews WHERE id=? AND kind=? AND plugin_id=? AND user_id=?");
    if (!own.b(review_id).b(kind).b(id).b(user_id).row()) { err = "评论不存在或无权修改"; return fail(); }
    DbStmt q(db_, "INSERT INTO plugin_review_attachments(review_id,kind,plugin_id,user_id,sha256,mime,width,height,size_bytes,storage_path,thumb_path,annotations_json,created_ms,image) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    if (!q.ok()) return fail();
    q.b(review_id).b(kind).b(id).b(user_id).b(rtutil::sha256Hex(bytes)).b(mime).b(width).b(height)
        .b((long long)bytes.size()).b(std::string()).b(std::string()).b(annotations.dump()).b(nowMs());
    if (sqlite3_bind_blob(q.get(), 14, bytes.data(), (int)bytes.size(), SQLITE_TRANSIENT) != SQLITE_OK || !q.done()) return fail();
    attachment_id = sqlite3_last_insert_rowid(db_);
    DbStmt off(db_, "UPDATE plugin_review_attachments SET active=0 WHERE review_id=? AND id<>?");
    if (!off.b(review_id).b(attachment_id).done()) return fail();
    if (!exec("COMMIT", err)) return fail();
    return true;
}

bool AdminDb::pluginFeedbackEventAdd(long long review_id, long long job_id, const std::string& event_type,
                                    long long actor_id, const json& detail, std::string& err) {
    if (review_id <= 0 || event_type.empty() || event_type.size() > 64 || !detail.is_object()) {
        err = "反馈事件参数不合法";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "INSERT INTO plugin_feedback_events(review_id,job_id,event_type,actor_id,detail_json,created_ms) "
                  "SELECT ?,?,?,?,?,? WHERE EXISTS(SELECT 1 FROM plugin_reviews WHERE id=?)");
    if (!q.b(review_id).b(job_id).b(event_type).b(actor_id).b(detail.dump()).b(nowMs()).b(review_id).done() ||
        sqlite3_changes(db_) != 1) {
        err = "保存反馈事件失败";
        return false;
    }
    return true;
}

bool AdminDb::pluginFeedbackVersionEventAdd(const std::string& kind, const std::string& id,
                                             const std::string& version, const std::string& arch,
                                             const std::string& event_type, long long actor_id,
                                             const json& detail, std::string& err) {
    if (kind.empty() || id.empty() || version.empty() || event_type.empty() || !detail.is_object()) {
        err = "反馈版本事件参数不合法";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "SELECT json_extract(j.target_json,'$.feedback.review_id'),j.id "
                  "FROM plugin_versions v JOIN plugin_ide_jobs j ON j.id=v.ide_feedback_job_id "
                  "WHERE v.kind=? AND v.plugin_id=? AND v.version=? "
                  "AND (?='' OR v.arch=?) AND v.ide_feedback_job_id>0 LIMIT 1");
    if (!q.b(kind).b(id).b(version).b(arch).b(arch).row()) {
        err = "反馈版本关联作业不存在";
        return false;
    }
    const long long review_id = sqlite3_column_int64(q.get(), 0);
    const long long job_id = sqlite3_column_int64(q.get(), 1);
    if (review_id <= 0) { err = "反馈版本缺少原评论"; return false; }
    DbStmt ins(db_, "INSERT INTO plugin_feedback_events(review_id,job_id,event_type,actor_id,detail_json,created_ms) VALUES(?,?,?,?,?,?)");
    if (!ins.b(review_id).b(job_id).b(event_type).b(actor_id).b(detail.dump()).b(nowMs()).done()) {
        err = "保存反馈版本事件失败";
        return false;
    }
    return true;
}

bool AdminDb::pluginFeedbackAnalysisGet(long long review_id, long long analysis_id, json& out) {
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "SELECT input_json,result_json FROM plugin_feedback_analyses WHERE review_id=? AND id=? AND status='succeeded'");
    if (!q.ok()) return false;
    q.b(review_id).b(analysis_id);
    const auto rc = sqlite3_step(q.get());
    if (rc == SQLITE_ROW) out = json{{"input", json::parse(jstr(q.get(), 0), nullptr, false)},
                                    {"result", json::parse(jstr(q.get(), 1), nullptr, false)}};
    return rc == SQLITE_ROW || rc == SQLITE_DONE;
}

bool AdminDb::pluginFeedbackConfirmationCreate(const std::string& kind, const std::string& id,
                                                   long long review_id, long long attachment_id,
                                                   long long analysis_id, long long project_id,
                                                   long long user_id, const std::string& intent,
                                                   const std::string& spec_sha256, long long& confirmation_id,
                                                   json& out, std::string& err) {
    if (review_id <= 0 || attachment_id <= 0 || analysis_id <= 0 || project_id <= 0 || user_id <= 0 ||
        intent.empty() || intent.size() > 4000 || spec_sha256.empty()) {
        err = "反馈确认参数不合法"; return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "SELECT r.updated_ms,a.sha256,a.annotations_json,a.width,a.height,f.input_json,f.result_json "
                  "FROM plugin_reviews r JOIN plugin_review_attachments a ON a.review_id=r.id "
                  "JOIN plugin_feedback_analyses f ON f.review_id=r.id "
                  "WHERE r.kind=? AND r.plugin_id=? AND r.id=? AND a.id=? AND a.active=1 "
                  "AND f.id=? AND f.status='succeeded' AND r.status='visible'");
    if (!q.b(kind).b(id).b(review_id).b(attachment_id).b(analysis_id).row()) {
        err = "反馈、截图或分析结果不存在"; return false;
    }
    const long long review_updated_ms = sqlite3_column_int64(q.get(), 0);
    const std::string attachment_sha = jstr(q.get(), 1);
    const std::string annotations = jstr(q.get(), 2);
    const int image_width = sqlite3_column_int(q.get(), 3);
    const int image_height = sqlite3_column_int(q.get(), 4);
    const std::string analysis_input = jstr(q.get(), 5);
    const std::string analysis_result = jstr(q.get(), 6);
    const json current_annotations = json::parse(annotations, nullptr, false);
    const json annotation_evidence = json{{"coordinate_space", "normalized"},
                                          {"image_width", image_width},
                                          {"image_height", image_height},
                                          {"rectangles", current_annotations}};
    const json parsed_input = json::parse(analysis_input, nullptr, false);
    if (!current_annotations.is_array() ||
        !matchesReviewAnalysis(db_, kind, id, review_id, attachment_id, parsed_input, annotation_evidence, attachment_sha)) {
        err = "分析使用的截图红框证据已失效，请重新分析"; return false;
    }
    const std::string annotations_sha = rtutil::sha256Hex(parsed_input.contains("attachments") ? parsed_input.at("attachments").dump() : annotation_evidence.dump());
    const std::string analysis_sha = rtutil::sha256Hex(analysis_result);
    DbStmt ins(db_, "INSERT INTO plugin_feedback_confirmations(review_id,attachment_id,analysis_id,project_id,user_id,intent,spec_sha256,review_updated_ms,attachment_sha256,annotations_sha256,analysis_sha256,created_ms) VALUES(?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(review_id,attachment_id,analysis_id,project_id,spec_sha256) DO UPDATE SET user_id=excluded.user_id,intent=excluded.intent,review_updated_ms=excluded.review_updated_ms,attachment_sha256=excluded.attachment_sha256,annotations_sha256=excluded.annotations_sha256,analysis_sha256=excluded.analysis_sha256,created_ms=excluded.created_ms");
    if (!ins.b(review_id).b(attachment_id).b(analysis_id).b(project_id).b(user_id).b(intent).b(spec_sha256)
            .b(review_updated_ms).b(attachment_sha).b(annotations_sha).b(analysis_sha).b(nowMs()).done()) {
        err = "保存反馈确认失败"; return false;
    }
    DbStmt saved(db_, "SELECT id FROM plugin_feedback_confirmations WHERE review_id=? AND attachment_id=? AND analysis_id=? AND project_id=? AND spec_sha256=?");
    if (!saved.b(review_id).b(attachment_id).b(analysis_id).b(project_id).b(spec_sha256).row()) return false;
    confirmation_id = dbColInt(saved.get(), 0);
    out = json{{"id", confirmation_id}, {"review_id", review_id}, {"attachment_id", attachment_id},
               {"analysis_id", analysis_id}, {"project_id", project_id}, {"review_updated_ms", review_updated_ms},
               {"attachment_sha256", attachment_sha}, {"annotations_sha256", annotations_sha},
               {"analysis_sha256", analysis_sha}, {"spec_sha256", spec_sha256}, {"intent", intent}};
    return true;
}

bool AdminDb::pluginFeedbackConfirmationGet(long long confirmation_id, const std::string& kind,
                                              const std::string& id, long long review_id,
                                              long long project_id, const std::string& intent,
                                              const std::string& spec_sha256, json& out) {
    if (confirmation_id <= 0 || review_id <= 0 || project_id <= 0 || intent.empty() || spec_sha256.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt q(db_, "SELECT c.id,c.attachment_id,c.analysis_id,c.user_id,c.intent,c.spec_sha256,c.review_updated_ms,c.attachment_sha256,c.annotations_sha256,c.analysis_sha256,r.updated_ms,a.sha256,a.annotations_json,a.width,a.height,f.input_json,f.result_json "
                  "FROM plugin_feedback_confirmations c JOIN plugin_reviews r ON r.id=c.review_id "
                  "JOIN plugin_review_attachments a ON a.id=c.attachment_id AND a.review_id=r.id "
                  "JOIN plugin_feedback_analyses f ON f.id=c.analysis_id AND f.review_id=r.id "
                  "WHERE c.id=? AND r.kind=? AND r.plugin_id=? AND c.review_id=? AND c.project_id=? "
                  "AND r.status='visible' AND a.active=1 AND f.status='succeeded'");
    if (!q.b(confirmation_id).b(kind).b(id).b(review_id).b(project_id).row()) return false;
    const std::string stored_intent = jstr(q.get(), 4);
    const std::string stored_spec = jstr(q.get(), 5);
    const long long current_review_ms = sqlite3_column_int64(q.get(), 10);
    const std::string current_attachment_sha = jstr(q.get(), 11);
    const std::string current_annotations = jstr(q.get(), 12);
    const int image_width = sqlite3_column_int(q.get(), 13);
    const int image_height = sqlite3_column_int(q.get(), 14);
    const json parsed_annotations = json::parse(current_annotations, nullptr, false);
    const json current_evidence = json{{"coordinate_space", "normalized"},
                                       {"image_width", image_width},
                                       {"image_height", image_height},
                                       {"rectangles", parsed_annotations}};
    const json analysis_input = json::parse(jstr(q.get(), 15), nullptr, false);
    const std::string current_analysis_result = jstr(q.get(), 16);
    const std::string current_analysis_sha = rtutil::sha256Hex(current_analysis_result);
    const auto aid = dbColInt(q.get(), 1);
    if (!parsed_annotations.is_array() ||
        !matchesReviewAnalysis(db_, kind, id, review_id, aid, analysis_input, current_evidence, current_attachment_sha) ||
        stored_intent != intent || stored_spec != spec_sha256 ||
        sqlite3_column_int64(q.get(), 6) != current_review_ms ||
        jstr(q.get(), 7) != current_attachment_sha ||
        jstr(q.get(), 8) != rtutil::sha256Hex(analysis_input.contains("attachments") ? analysis_input.at("attachments").dump() : current_evidence.dump()) ||
        jstr(q.get(), 9) != current_analysis_sha) return false;
    out = json{{"id", sqlite3_column_int64(q.get(), 0)}, {"attachment_id", sqlite3_column_int64(q.get(), 1)},
               {"analysis_id", sqlite3_column_int64(q.get(), 2)}, {"user_id", sqlite3_column_int64(q.get(), 3)},
               {"intent", stored_intent}, {"spec_sha256", stored_spec},
               {"review_updated_ms", current_review_ms}, {"attachment_sha256", current_attachment_sha},
               {"annotations_sha256", jstr(q.get(), 8)}, {"analysis_sha256", current_analysis_sha},
               {"annotations", parsed_annotations},
               {"analysis", json::parse(current_analysis_result, nullptr, false)}};
    if (analysis_input.contains("attachments")) out["attachments"] = analysis_input.at("attachments");
    return true;
}

bool AdminDb::pluginFeedbackHistory(const std::string& kind, const std::string& id, long long review_id,
                                     bool moderate, json& out) {
    std::lock_guard<std::mutex> lk(mu_);
    DbStmt review(db_, "SELECT status FROM plugin_reviews WHERE kind=? AND plugin_id=? AND id=?");
    if (!review.b(kind).b(id).b(review_id).row() || (!moderate && jstr(review.get(), 0) != "visible")) return false;
    sqlite3_stmt* st = nullptr;
    out = json{{"analyses", json::array()}, {"events", json::array()}};
    if (sqlite3_prepare_v2(db_, "SELECT id,job_id,model,status,input_json,result_json,created_ms,finished_ms FROM plugin_feedback_analyses WHERE review_id=? ORDER BY id",
                           -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, review_id);
    while (sqlite3_step(st) == SQLITE_ROW) {
        json input = json::parse(jstr(st, 4), nullptr, false);
        json result = json::parse(jstr(st, 5), nullptr, false);
        out["analyses"].push_back(json{{"id", sqlite3_column_int64(st, 0)}, {"job_id", sqlite3_column_int64(st, 1)},
                                             {"model", jstr(st, 2)}, {"status", jstr(st, 3)},
                                             {"input", input.is_object() ? input : json::object()},
                                             {"result", result.is_object() ? result : json::object()},
                                             {"created_ms", sqlite3_column_int64(st, 6)},
                                             {"finished_ms", sqlite3_column_int64(st, 7)}});
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(db_, "SELECT id,job_id,event_type,actor_id,detail_json,created_ms FROM plugin_feedback_events WHERE review_id=? ORDER BY id",
                           -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, review_id);
    while (sqlite3_step(st) == SQLITE_ROW) {
        json detail = json::parse(jstr(st, 4), nullptr, false);
        out["events"].push_back(json{{"id", sqlite3_column_int64(st, 0)}, {"job_id", sqlite3_column_int64(st, 1)},
                                          {"event_type", jstr(st, 2)}, {"actor_id", sqlite3_column_int64(st, 3)},
                                          {"detail", detail.is_object() ? detail : json::object()},
                                          {"created_ms", sqlite3_column_int64(st, 5)}});
    }
    sqlite3_finalize(st);
    return true;
}

bool AdminDb::pluginReviewDeleteMine(const std::string& kind, const std::string& id, long long user_id,
                                     std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!exec("BEGIN", err)) return false;
    DbStmt q(db_, "DELETE FROM plugin_reviews WHERE kind=? AND plugin_id=? AND user_id=?");
    if (q.b(kind).b(id).b(user_id).done() && sqlite3_changes(db_) == 1 && recalcRatingStats(db_, kind, id) && exec("COMMIT", err))
        return true;
    if (err.empty()) err = "评论不存在或无法删除";
    std::string ignored;
    exec("ROLLBACK", ignored);
    return false;
}

bool AdminDb::pluginReviewSetStatus(const std::string& kind, const std::string& id,
                                    long long review_id, const std::string& status, std::string& err) {
    if (status != "visible" && status != "hidden") {
        err = "status 只能是 visible/hidden";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (!exec("BEGIN", err)) return false;
    auto finish = [&](bool ok) {
        if (ok) exec("COMMIT", err);
        else exec("ROLLBACK", err);
        return ok;
    };
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "UPDATE plugin_reviews SET status=? WHERE id=? AND kind=? AND plugin_id=?",
            -1, &st, nullptr) != SQLITE_OK) {
        finish(false);
        err = "更新评论状态失败";
        return false;
    }
    sqlite3_bind_text(st, 1, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, review_id);
    sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, id.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) { finish(false); err = "更新评论状态失败"; return false; }
    if (n == 0) { finish(false); err = "评论不存在"; return false; }
    if (!recalcRatingStats(db_, kind, id)) return finish(false);
    return finish(true);
}

bool AdminDb::pluginIdeFeedbackRelease(long long job_id, std::string& state) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT state FROM plugin_versions WHERE ide_feedback_job_id>0 "
                                 "AND ide_feedback_job_id=?1 LIMIT 1", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(st, 1, job_id);
    const int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) state = jstr(st, 0);
    sqlite3_finalize(st);
    return rc == SQLITE_ROW || rc == SQLITE_DONE;
}

bool AdminDb::pluginIdeFeedbackReview(const std::string& kind, const std::string& id,
                                      long long review_id, json& review) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT content,version,updated_ms FROM plugin_reviews "
                                 "WHERE kind=? AND plugin_id=? AND id=? AND status='visible'",
                           -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, review_id);
    const int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        review = json{{"content", jstr(st, 0)}, {"reported_version", jstr(st, 1)},
                      {"updated_ms", sqlite3_column_int64(st, 2)}};
    sqlite3_finalize(st);
    if (rc == SQLITE_ROW) return reviewImages(db_, kind, id, review_id, review["attachments"]);
    return rc == SQLITE_DONE;
}

bool AdminDb::pluginReviewsList(const std::string& kind, const std::string& id, int page,
                                int page_size, bool include_hidden, long long viewer_user_id,
                                std::string& json_out, long long review_id) {
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 20;
    if (page_size > 50) page_size = 50;
    std::lock_guard<std::mutex> lk(mu_);
    json out;
    std::string where = "kind=? AND plugin_id=?";
    if (!include_hidden) where += " AND status='visible'";
    if (review_id > 0) where += " AND id=?";
    int total = 0;
    {
        sqlite3_stmt* st = nullptr;
        std::string sql = "SELECT COUNT(*) FROM plugin_reviews WHERE " + where;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        if (review_id > 0) sqlite3_bind_int64(st, 3, review_id);
        if (sqlite3_step(st) == SQLITE_ROW) total = (int)sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    {
        json items = json::array();
        sqlite3_stmt* st = nullptr;
        std::string sql =
            "SELECT id,user_id,username,score,content,version,status,created_ms,updated_ms"
            " FROM plugin_reviews WHERE " + where + " ORDER BY created_ms DESC,id DESC LIMIT ? OFFSET ?";
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        if (review_id > 0) sqlite3_bind_int64(st, 3, review_id);
        const int idx = review_id > 0 ? 4 : 3;
        sqlite3_bind_int(st, idx, page_size);
        sqlite3_bind_int64(st, idx + 1, (static_cast<long long>(page) - 1) * page_size);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const long long rid = sqlite3_column_int64(st, 0);
            json item{{"id", rid},
                      {"user_id", sqlite3_column_int64(st, 1)}, {"username", jstr(st, 2)},
                      {"score", (int)sqlite3_column_int(st, 3)}, {"content", jstr(st, 4)},
                      {"version", jstr(st, 5)}, {"status", jstr(st, 6)},
                      {"created_ms", sqlite3_column_int64(st, 7)},
                      {"updated_ms", sqlite3_column_int64(st, 8)}, {"attachments", json::array()}};
            if (!reviewImages(db_, kind, id, rid, item["attachments"])) { sqlite3_finalize(st); return false; }
            items.push_back(std::move(item));
        }
        sqlite3_finalize(st);
        out["items"] = items;
        out["total"] = total;
        out["page"] = page;
        out["page_size"] = page_size;
    }
    {
        sqlite3_stmt* st = nullptr;
        const char* sql =
            "SELECT j.id,j.project_id,j.status,v.version,v.state,v.arch "
            "FROM plugin_ide_jobs j LEFT JOIN plugin_versions v ON v.ide_feedback_job_id=j.id "
            "AND v.ide_feedback_job_id>0 AND v.kind=?3 AND v.plugin_id=?4 "
            "WHERE json_type(j.target_json,'$.feedback')='object' "
            "AND json_extract(j.target_json,'$.feedback.review_id')=?1 "
            "AND json_extract(j.target_json,'$.feedback.updated_ms')=?2 "
            "AND json_extract(j.target_json,'$.feedback.kind')=?3 "
            "AND json_extract(j.target_json,'$.feedback.plugin_id')=?4 "
            "ORDER BY CASE WHEN v.state IN ('published','unlisted','deprecated') THEN 1 ELSE 0 END DESC,j.id DESC LIMIT 1";
        if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
        for (auto& item : out["items"]) {
            sqlite3_bind_int64(st, 1, item.at("id").get<long long>());
            sqlite3_bind_int64(st, 2, item.at("updated_ms").get<long long>());
            sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, id.c_str(), -1, SQLITE_TRANSIENT);
            const int rc = sqlite3_step(st);
            if (rc == SQLITE_ROW) {
                const std::string version = jstr(st, 3), state = jstr(st, 4);
                json iteration{{"job_id", sqlite3_column_int64(st, 0)},
                               {"project_id", sqlite3_column_int64(st, 1)}, {"status", jstr(st, 2)},
                               {"release_state", state}};
                if (state == "published" || state == "unlisted" || state == "deprecated") {
                    iteration["fixed_version"] = version;
                    iteration["fixed_arch"] = jstr(st, 5);
                }
                item["iteration"] = std::move(iteration);
            } else if (rc != SQLITE_DONE) {
                sqlite3_finalize(st);
                return false;
            }
            sqlite3_reset(st);
        }
        sqlite3_finalize(st);
    }
    {
        json summary;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT rating_avg,rating_count,review_count,ratings_json FROM plugin_stats"
                " WHERE kind=? AND plugin_id=?",
                -1, &st, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                json hist = json::parse(jstr(st, 3), nullptr, false);
                if (!hist.is_array()) hist = json::array({0, 0, 0, 0, 0});
                summary = json{{"rating_avg", sqlite3_column_double(st, 0)},
                               {"rating_count", sqlite3_column_int64(st, 1)},
                               {"review_count", sqlite3_column_int64(st, 2)},
                               {"ratings", hist}};
            }
        }
        sqlite3_finalize(st);
        if (summary.is_null())
            summary = json{{"rating_avg", 0.0}, {"rating_count", 0}, {"review_count", 0},
                           {"ratings", json::array({0, 0, 0, 0, 0})}};
        out["summary"] = summary;
    }
    {
        json mine = nullptr;
        if (viewer_user_id > 0) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "SELECT id,score,content,version,status,updated_ms FROM plugin_reviews"
                    " WHERE kind=? AND plugin_id=? AND user_id=?",
                    -1, &st, nullptr) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 3, viewer_user_id);
                if (sqlite3_step(st) == SQLITE_ROW) {
                    mine = json{{"id", sqlite3_column_int64(st, 0)},
                                {"score", (int)sqlite3_column_int(st, 1)},
                                {"content", jstr(st, 2)}, {"version", jstr(st, 3)},
                                {"status", jstr(st, 4)},
                                {"updated_ms", sqlite3_column_int64(st, 5)}};
                }
            }
            sqlite3_finalize(st);
        }
        if (mine.is_object() && !reviewImages(db_, kind, id, mine.at("id").get<long long>(), mine["attachments"])) return false;
        out["mine"] = mine;
    }
    json_out = out.dump();
    return true;
}

bool AdminDb::pluginRecordMetric(const std::string& kind, const std::string& id,
                                 const std::string& event) {
    std::string col;
    if (event == "download") col = "downloads";
    else if (event == "install") col = "installs";
    else if (event == "install_fail") col = "install_fail";
    else if (event == "view") col = "views";
    else return false;
    std::lock_guard<std::mutex> lk(mu_);
    std::string err;
    if (!exec("BEGIN", err)) return false;
    auto finish = [&](bool ok) { exec(ok ? "COMMIT" : "ROLLBACK", err); return ok; };
    std::string day = utcDay(0);
    sqlite3_stmt* st = nullptr;
    {
        std::string sql = "INSERT INTO plugin_metric_daily(day,kind,plugin_id," + col +
                          ") VALUES(?,?,?,1) ON CONFLICT(day,kind,plugin_id) DO UPDATE SET " + col +
                          "=" + col + "+1";
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return finish(false);
        sqlite3_bind_text(st, 1, day.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, id.c_str(), -1, SQLITE_TRANSIENT);
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) return finish(false);
    }
    if (!ensureStats(db_, kind, id)) return finish(false);
    {
        std::string sql;
        if (event == "download")
            sql = "UPDATE plugin_stats SET download_count=download_count+1 WHERE kind=? AND plugin_id=?";
        else if (event == "install")
            sql = "UPDATE plugin_stats SET install_count=install_count+1,"
                  " install_success_count=install_success_count+1 WHERE kind=? AND plugin_id=?";
        else if (event == "install_fail")
            sql = "UPDATE plugin_stats SET install_count=install_count+1 WHERE kind=? AND plugin_id=?";
        else
            sql = "UPDATE plugin_stats SET view_count=view_count+1 WHERE kind=? AND plugin_id=?";
        st = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return finish(false);
        sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
        bool ok = sqlite3_step(st) == SQLITE_DONE;
        sqlite3_finalize(st);
        if (!ok) return finish(false);
    }
    return finish(true);
}

// ---------------------------------------------------------------- 推荐位

bool AdminDb::pluginRecommendationsList(const std::string& slot, const std::string& kind,
                                        bool admin_view, std::string& json_out) {
    (void)admin_view;
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql =
        "SELECT id,slot,kind,plugin_id,sort,start_ms,end_ms,remark,created_by,created_ms"
        " FROM plugin_recommendations WHERE 1=1";
    if (!slot.empty()) sql += " AND slot=?";
    if (!kind.empty()) sql += " AND kind=?";
    sql += " ORDER BY slot,sort,id";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    int idx = 1;
    if (!slot.empty()) sqlite3_bind_text(st, idx++, slot.c_str(), -1, SQLITE_TRANSIENT);
    if (!kind.empty()) sqlite3_bind_text(st, idx++, kind.c_str(), -1, SQLITE_TRANSIENT);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        items.push_back(json{{"id", sqlite3_column_int64(st, 0)}, {"slot", jstr(st, 1)},
                             {"kind", jstr(st, 2)}, {"plugin_id", jstr(st, 3)},
                             {"sort", sqlite3_column_int64(st, 4)},
                             {"start_ms", sqlite3_column_int64(st, 5)},
                             {"end_ms", sqlite3_column_int64(st, 6)}, {"remark", jstr(st, 7)},
                             {"created_by", sqlite3_column_int64(st, 8)},
                             {"created_ms", sqlite3_column_int64(st, 9)}});
    }
    sqlite3_finalize(st);
    json_out = items.dump();
    return true;
}

bool AdminDb::pluginRecommendationActive(const std::string& slot, const std::string& kind,
                                         long long now_ms, std::string& json_out) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql =
        "SELECT id,slot,kind,plugin_id,sort,remark FROM plugin_recommendations"
        " WHERE slot=? AND (?='' OR kind=? OR kind='') AND start_ms<=? AND (end_ms=0 OR end_ms>=?)"
        " ORDER BY sort,id";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, slot.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, now_ms);
    sqlite3_bind_int64(st, 5, now_ms);
    json items = json::array();
    while (sqlite3_step(st) == SQLITE_ROW) {
        items.push_back(json{{"id", sqlite3_column_int64(st, 0)}, {"slot", jstr(st, 1)},
                             {"kind", jstr(st, 2)}, {"plugin_id", jstr(st, 3)},
                             {"sort", sqlite3_column_int64(st, 4)}, {"remark", jstr(st, 5)}});
    }
    sqlite3_finalize(st);
    json_out = items.dump();
    return true;
}

bool AdminDb::pluginRecommendationAdd(const std::string& slot, const std::string& kind,
                                      const std::string& plugin_id, long long sort,
                                      long long start_ms, long long end_ms,
                                      const std::string& remark, long long created_by,
                                      long long& out_id, std::string& err) {
    if (slot.empty() || plugin_id.empty()) {
        err = "slot/plugin_id 不能为空";
        return false;
    }
    if (end_ms > 0 && start_ms > end_ms) {
        err = "end_ms 不能小于 start_ms";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO plugin_recommendations(slot,kind,plugin_id,sort,start_ms,end_ms,remark,"
            " created_by,created_ms) VALUES(?,?,?,?,?,?,?,?,?)",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "添加推荐失败";
        return false;
    }
    sqlite3_bind_text(st, 1, slot.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, plugin_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 4, sort);
    sqlite3_bind_int64(st, 5, start_ms);
    sqlite3_bind_int64(st, 6, end_ms);
    sqlite3_bind_text(st, 7, remark.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 8, created_by);
    sqlite3_bind_int64(st, 9, nowMs());
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) {
        err = (rc == SQLITE_CONSTRAINT) ? "该推荐位已存在该插件" : "添加推荐失败";
        return false;
    }
    out_id = sqlite3_last_insert_rowid(db_);
    return true;
}

bool AdminDb::pluginRecommendationUpdate(long long id, long long sort, long long start_ms,
                                         long long end_ms, const std::string& remark,
                                         std::string& err) {
    if (end_ms > 0 && start_ms > end_ms) {
        err = "end_ms 不能小于 start_ms";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "UPDATE plugin_recommendations SET sort=?,start_ms=?,end_ms=?,remark=? WHERE id=?",
            -1, &st, nullptr) != SQLITE_OK) {
        err = "更新推荐失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, sort);
    sqlite3_bind_int64(st, 2, start_ms);
    sqlite3_bind_int64(st, 3, end_ms);
    sqlite3_bind_text(st, 4, remark.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 5, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) { err = "更新推荐失败"; return false; }
    if (n == 0) { err = "推荐不存在"; return false; }
    return true;
}

bool AdminDb::pluginRecommendationDelete(long long id, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM plugin_recommendations WHERE id=?", -1, &st, nullptr) !=
        SQLITE_OK) {
        err = "删除推荐失败";
        return false;
    }
    sqlite3_bind_int64(st, 1, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) { err = "删除推荐失败"; return false; }
    if (n == 0) { err = "推荐不存在"; return false; }
    return true;
}

bool AdminDb::pluginDevTokenCreate(long long dev_id, long long user_id, const std::string& name,
                                  long long expires_at_ms, const std::string& by,
                                  std::string& plain_out, std::string& json_out, std::string& err) {
    if (name.size() > 64) { err = "名称过长"; return false; }
    plain_out = rtutil::newAdminToken();
    if (plain_out.empty()) { err = "随机数不可用"; return false; }
    std::string hash = rtutil::sha256Hex(plain_out);
    std::string prefix = rtutil::tokenPrefix(plain_out);
    std::lock_guard<std::mutex> lk(mu_);
    std::string uname, ustatus;
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT username,status FROM users WHERE id=?", -1, &st, nullptr) !=
            SQLITE_OK) { err = "db error"; return false; }
        sqlite3_bind_int64(st, 1, user_id);
        if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); err = "账号不存在"; return false; }
        uname = jstr(st, 0);
        ustatus = jstr(st, 1);
        sqlite3_finalize(st);
    }
    if (ustatus != "active") { err = "账号已停用"; return false; }
    {
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT 1 FROM plugin_developer_members WHERE developer_id=? AND user_id=?", -1,
                &st, nullptr) != SQLITE_OK) { err = "db error"; return false; }
        sqlite3_bind_int64(st, 1, dev_id);
        sqlite3_bind_int64(st, 2, user_id);
        bool member = sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
        if (!member) { err = "该账号不是此开发者的成员"; return false; }
    }
    long long now = nowMs();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO admin_tokens(user_id,username,name,token_hash,token_prefix,status,"
            "expires_at_ms,created_by,created_ms,purpose) VALUES(?,?,?,?,?,'active',?,?,?,'plugin_publish')",
            -1, &st, nullptr) != SQLITE_OK) { err = "创建发布令牌失败"; return false; }
    sqlite3_bind_int64(st, 1, user_id);
    sqlite3_bind_text(st, 2, uname.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, prefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, expires_at_ms);
    sqlite3_bind_text(st, 7, by.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 8, now);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) { err = "创建发布令牌失败"; return false; }
    long long id = sqlite3_last_insert_rowid(db_);
    json_out = json{{"id", id}, {"user_id", user_id}, {"username", uname}, {"name", name},
                    {"token_prefix", prefix}, {"status", "active"},
                    {"expires_at_ms", expires_at_ms}, {"created_by", by},
                    {"created_ms", now}, {"purpose", "plugin_publish"}}.dump();
    return true;
}

bool AdminDb::pluginVersionDelete(const std::string& kind, const std::string& id,
                                  const std::string& version, const std::string& arch,
                                  std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!exec("BEGIN", err)) return false;
    auto finish = [&](bool ok) {
        if (ok) exec("COMMIT", err);
        else exec("ROLLBACK", err);
        return ok;
    };
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM plugin_versions WHERE kind=? AND plugin_id=? AND version=? AND arch=?",
            -1, &st, nullptr) != SQLITE_OK) return finish(false);
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, version.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, arch.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    int n = sqlite3_changes(db_);
    sqlite3_finalize(st);
    if (!ok) { finish(false); return false; }
    if (n == 0) { finish(false); return true; }
    long long left = 0;
    st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM plugin_versions WHERE kind=? AND plugin_id=?",
                           -1, &st, nullptr) != SQLITE_OK)
        return finish(false);
    sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) left = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (left == 0) {
        // 删除最后一个版本：插件档案与附属数据一并清理，不留空壳详情
        const char* del_sql[] = {
            "DELETE FROM plugin_profiles WHERE kind=? AND plugin_id=?",
            "DELETE FROM plugin_stats WHERE kind=? AND plugin_id=?",
            "DELETE FROM plugin_reviews WHERE kind=? AND plugin_id=?",
            "DELETE FROM plugin_recommendations WHERE kind=? AND plugin_id=?",
            "DELETE FROM plugin_metric_daily WHERE kind=? AND plugin_id=?",
        };
        for (const char* sql : del_sql) {
            st = nullptr;
            if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return finish(false);
            sqlite3_bind_text(st, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, id.c_str(), -1, SQLITE_TRANSIENT);
            bool dok = sqlite3_step(st) == SQLITE_DONE;
            sqlite3_finalize(st);
            if (!dok) return finish(false);
        }
    } else if (!recomputeProfile(db_, kind, id, nowMs())) {
        return finish(false);
    }
    if (!syncTagUsage(db_)) return finish(false);
    return finish(true);
}

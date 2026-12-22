// 插件开放平台：榜单、推荐位补位、相似推荐与榜单权重配置。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_rank.hpp"
#include "plugins/plugin_repo.hpp"
#include "plugins/plugin_service.hpp"

#include "cpputil/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::string js(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}

long long ji(const json& j, const char* k, long long def = 0) {
    if (!j.is_object() || !j.contains(k) || !j[k].is_number()) return def;
    return j[k].is_number_integer() ? j[k].get<long long>() : (long long)j[k].get<double>();
}

bool tagMatch(const json& p, const std::string& tag) {
    if (tag.empty()) return true;
    if (!p.contains("tags") || !p["tags"].is_array()) return false;
    for (auto& t : p["tags"])
        if (t.is_string() && t.get<std::string>() == tag) return true;
    return false;
}

std::string lowerStr(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

bool filtersOk(const json& p, const std::string& kind, const std::string& ftype,
               const std::string& fcat, const std::string& ftag) {
    if (!kind.empty() && js(p, "kind") != kind) return false;
    if (!ftype.empty() && js(p, "type") != ftype) return false;
    if (!fcat.empty() && js(p, "category") != fcat) return false;
    if (!tagMatch(p, ftag)) return false;
    return true;
}

void fillWindow(pluginsvc::RankEntry& e, const pluginsvc::Catalog& c, const std::string& window) {
    const std::string key = pluginsvc::pluginKey(e.kind, e.id);
    if (window == "7d") {
        e.w_downloads = e.f.downloads_7d;
        e.w_installs = e.f.installs_7d;
    } else if (window == "30d") {
        e.w_installs = e.f.installs_30d;
        auto it = c.windows.find(key);
        e.w_downloads = it != c.windows.end() ? it->second.downloads_30d : e.f.downloads_7d;
    } else {
        e.w_downloads = e.f.download_count;
        e.w_installs = e.f.install_count;
    }
}

double dimensionScore(const pluginsvc::RankEntry& e, const std::string& dim, double hot,
                      const pluginplatform::RankWeights& w) {
    if (dim == "hot") return hot;
    if (dim == "rating")
        return pluginplatform::bayesRating((double)e.f.rating_sum, (double)e.f.rating_count,
                                           w.bayes_c, w.bayes_m);
    if (dim == "downloads") return (double)e.w_downloads;
    if (dim == "installs") return (double)e.w_installs;
    if (dim == "new") return (double)e.f.published_ms;
    if (dim == "trending") return pluginplatform::trendingScore(e.f);
    return 0.0;
}

json similarItems(const pluginsvc::Catalog& catalog, const std::string& kind, const std::string& id,
                  int limit, const pluginplatform::RankWeights& w, long long now_ms) {
    json out = json::array();
    if (limit < 1) limit = 5;
    if (limit > 20) limit = 20;
    pluginplatform::PluginFeatures self = pluginsvc::featuresOf(catalog, kind, id);
    std::vector<pluginsvc::RankEntry> cands;
    for (auto& kv : catalog.profiles) {
        const json& p = kv.second;
        std::string k = js(p, "kind"), pid = js(p, "plugin_id");
        if (k == kind && pid == id) continue;
        if (!pluginsvc::profileVisiblePublic(p)) continue;
        pluginsvc::RankEntry e;
        e.kind = k;
        e.id = pid;
        e.f = pluginsvc::featuresOf(catalog, k, pid);
        cands.push_back(e);
    }
    std::vector<double> hot;
    pluginsvc::computeHotScores(cands, w, now_ms, hot);
    struct Sim { size_t i; double score; };
    std::vector<Sim> sims;
    for (size_t i = 0; i < cands.size(); ++i) {
        double sc = pluginplatform::similarity(self, cands[i].f, w, now_ms, hot[i]);
        if (sc <= 0) continue;
        sims.push_back({i, sc});
    }
    std::sort(sims.begin(), sims.end(), [&](const Sim& a, const Sim& b) {
        if (a.score != b.score) return a.score > b.score;
        if (cands[a.i].kind != cands[b.i].kind) return cands[a.i].kind < cands[b.i].kind;
        return cands[a.i].id < cands[b.i].id;
    });
    for (size_t n = 0; n < sims.size() && (int)n < limit; ++n) {
        auto& e = cands[sims[n].i];
        json item = pluginsvc::buildItem(catalog, e.kind, e.id, hot[sims[n].i], false, false);
        item["similarity"] = sims[n].score;
        item["reason"] = pluginplatform::similarityReason(self, e.f);
        out.push_back(item);
    }
    return out;
}

void handleRankings(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    if (!kind.empty() && !pluginrepo::validKind(kind)) {
        apiBad(ctx, "kind 只能是 agent/relay/client");
        return;
    }
    std::string ftype = ctx->param("type");
    std::string fcat = ctx->param("category");
    std::string ftag = ctx->param("tag");
    std::string q = lowerStr(ctx->param("q"));
    std::string dim = ctx->param("dimension");
    if (dim.empty()) dim = "hot";
    static const std::set<std::string> dims = {"hot", "rating", "downloads", "installs", "new",
                                               "trending"};
    if (!dims.count(dim)) {
        apiBad(ctx, "dimension 只能是 hot/rating/downloads/installs/new/trending");
        return;
    }
    std::string window = ctx->param("window");
    if (window.empty()) window = "7d";
    if (window != "7d" && window != "30d" && window != "all") {
        apiBad(ctx, "window 只能是 7d/30d/all");
        return;
    }
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 20;
    if (page_size > 100) page_size = 100;
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    auto w = pluginsvc::loadRankWeights(d);
    long long now = AdminDb::nowMs();
    std::vector<pluginsvc::RankEntry> entries;
    for (auto& kv : catalog.profiles) {
        const json& p = kv.second;
        if (!pluginsvc::profileVisiblePublic(p)) continue;
        if (!filtersOk(p, kind, ftype, fcat, ftag)) continue;
        pluginsvc::RankEntry e;
        e.kind = js(p, "kind");
        e.id = js(p, "plugin_id");
        if (!q.empty()) {
            std::string hay = e.id + " " + pluginsvc::profileText(catalog, e.kind, e.id, "name", e.id) +
                              " " + pluginsvc::profileText(catalog, e.kind, e.id, "description", "");
            if (p.contains("tags") && p["tags"].is_array())
                for (auto& t : p["tags"])
                    if (t.is_string()) hay += " " + t.get<std::string>();
            if (p.contains("keywords") && p["keywords"].is_array())
                for (auto& t : p["keywords"])
                    if (t.is_string()) hay += " " + t.get<std::string>();
            if (lowerStr(hay).find(q) == std::string::npos) continue;
        }
        e.f = pluginsvc::featuresOf(catalog, e.kind, e.id);
        fillWindow(e, catalog, window);
        entries.push_back(e);
    }
    std::vector<double> hot;
    pluginsvc::computeHotScores(entries, w, now, hot);
    std::map<std::string, double> hot_map;
    for (size_t i = 0; i < entries.size(); ++i)
        hot_map[pluginsvc::pluginKey(entries[i].kind, entries[i].id)] = hot[i];
    // 用同一份窗口值排序（hot 用内部 7d/30d 指标）
    pluginsvc::sortRankEntries(entries, dim, w, now);
    int total = (int)entries.size();
    int start = (page - 1) * page_size;
    json items = json::array();
    for (int i = start; i < total && i < start + page_size; ++i) {
        auto& e = entries[i];
        std::string key = pluginsvc::pluginKey(e.kind, e.id);
        double hot_v = hot_map.count(key) ? hot_map[key] : 0.0;
        json item = pluginsvc::buildItem(catalog, e.kind, e.id, hot_v, false, false);
        item["rank"] = i + 1;
        item["score"] = dimensionScore(e, dim, hot_v, w);
        item["reason"] = dim == "hot" ? std::string("综合热度")
                                       : pluginplatform::fallbackReason(dim);
        items.push_back(item);
    }
    apiJson(ctx, json{{"items", items}, {"total", total}, {"dimension", dim},
                      {"window", window}, {"page", page}, {"page_size", page_size}});
}

json fallbackConfigJson(const AdminDeps& d) {
    std::string s = d.settings ? d.settings->strOf("plugin_recommend_fallback", "") : std::string();
    json j = json::parse(s, nullptr, false);
    if (!j.is_object()) j = json::object();
    auto dims = pluginsvc::loadFallbackDims(d);
    json out = json{{"featured", dims["featured"]}, {"banner", dims["banner"]},
                    {"kind_top", dims["kind_top"]}, {"category_top", dims["category_top"]},
                    {"limit_max", pluginsvc::fallbackLimitMax(d)}};
    return out;
}

void handleRecommended(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string slot = ctx->param("slot");
    if (slot.empty()) slot = "featured";
    static const std::set<std::string> slots = {"featured", "banner", "kind_top",
                                                "category_top"};
    if (!slots.count(slot)) {
        apiBad(ctx, "slot 只能是 featured/banner/kind_top/category_top");
        return;
    }
    std::string kind = ctx->param("kind");
    if (!kind.empty() && !pluginrepo::validKind(kind)) {
        apiBad(ctx, "kind 只能是 agent/relay/client");
        return;
    }
    std::string ftype = ctx->param("type");
    std::string fcat = ctx->param("category");
    std::string ftag = ctx->param("tag");
    int limit = atoi(ctx->param("limit").c_str());
    if (limit <= 0) limit = 6;
    if (limit > 20) limit = 20;
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    long long now = AdminDb::nowMs();
    auto w = pluginsvc::loadRankWeights(d);
    json items = json::array();
    std::set<std::string> used;

    // 1) 人工推荐位（已按时间窗过滤；按 sort/id）
    struct Manual { int sort; long long id; std::string kind, idp; json rec; };
    std::vector<Manual> manual;
    for (auto& kv : catalog.recommendations) {
        for (auto& r : kv.second) {
            if (js(r, "slot") != slot) continue;
            if (!kind.empty() && js(r, "kind") != kind) continue;
            std::string k = js(r, "kind"), pid = js(r, "plugin_id");
            const json* p = pluginsvc::findProfile(catalog, k, pid);
            if (!p || !pluginsvc::profileVisiblePublic(*p)) continue;
            if (!filtersOk(*p, kind, ftype, fcat, ftag)) continue;
            manual.push_back({(int)ji(r, "sort"), ji(r, "id"), k, pid, r});
        }
    }
    std::sort(manual.begin(), manual.end(), [](const Manual& a, const Manual& b) {
        if (a.sort != b.sort) return a.sort < b.sort;
        if (a.kind != b.kind) return a.kind < b.kind;
        if (a.idp != b.idp) return a.idp < b.idp;
        return a.id < b.id;
    });
    std::vector<std::pair<std::string, std::string>> all_cands;
    for (auto& kv : catalog.profiles)
        if (pluginsvc::profileVisiblePublic(kv.second))
            all_cands.push_back({js(kv.second, "kind"), js(kv.second, "plugin_id")});
    for (auto& m : manual) {
        if ((int)items.size() >= limit) break;
        std::string key = pluginsvc::pluginKey(m.kind, m.idp);
        if (used.count(key)) continue;
        used.insert(key);
        double hot = pluginsvc::hotScoreOf(catalog, m.kind, m.idp, w, all_cands, now);
        json item = pluginsvc::buildItem(catalog, m.kind, m.idp, hot, false, false);
        item["source"] = "manual";
        item["reason"] = "运营推荐";
        item["remark"] = js(m.rec, "remark");
        items.push_back(item);
    }
    // 2) 不足 limit 时算法补位
    if ((int)items.size() < limit) {
        auto dims = pluginsvc::loadFallbackDims(d);
        std::string dim = dims.count(slot) ? dims[slot] : "hot";
        static const std::set<std::string> dim_ok = {"hot", "rating", "downloads", "installs",
                                                     "new", "trending"};
        if (!dim_ok.count(dim)) dim = "hot";
        std::vector<pluginsvc::RankEntry> entries;
        for (auto& pr : all_cands) {
            if (used.count(pluginsvc::pluginKey(pr.first, pr.second))) continue;
            const json* p = pluginsvc::findProfile(catalog, pr.first, pr.second);
            if (!p || !filtersOk(*p, kind, ftype, fcat, ftag)) continue;
            pluginsvc::RankEntry e;
            e.kind = pr.first;
            e.id = pr.second;
            e.f = pluginsvc::featuresOf(catalog, e.kind, e.id);
            fillWindow(e, catalog, "7d");
            entries.push_back(e);
        }
        std::vector<double> hot;
        pluginsvc::computeHotScores(entries, w, now, hot);
        std::map<std::string, double> hot_map;
        for (size_t i = 0; i < entries.size(); ++i)
            hot_map[pluginsvc::pluginKey(entries[i].kind, entries[i].id)] = hot[i];
        pluginsvc::sortRankEntries(entries, dim, w, now);
        for (auto& e : entries) {
            if ((int)items.size() >= limit) break;
            std::string key = pluginsvc::pluginKey(e.kind, e.id);
            if (used.count(key)) continue;
            used.insert(key);
            double hot_v = hot_map.count(key) ? hot_map[key] : 0.0;
            json item = pluginsvc::buildItem(catalog, e.kind, e.id, hot_v, false, false);
            item["source"] = "algorithm";
            item["reason"] = pluginplatform::fallbackReason(dim);
            items.push_back(item);
        }
    }
    apiJson(ctx, json{{"slot", slot}, {"items", items}});
}

void handleSimilar(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind"), id = ctx->param("id");
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(id)) {
        apiBad(ctx, "kind/id 不合法");
        return;
    }
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    const json* p = pluginsvc::findProfile(catalog, kind, id);
    if (!p || !pluginsvc::profileVisiblePublic(*p)) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    int limit = atoi(ctx->param("limit").c_str());
    if (limit <= 0) limit = 5;
    if (limit > 20) limit = 20;
    auto w = pluginsvc::loadRankWeights(d);
    json items = similarItems(catalog, kind, id, limit, w, AdminDb::nowMs());
    apiJson(ctx, json{{"kind", kind}, {"id", id}, {"items", items}});
}

json rankConfigJson(const AdminDeps& d) {
    return json{{"weights", pluginplatform::rankWeightsJson(pluginsvc::loadRankWeights(d))},
                {"fallback", fallbackConfigJson(d)},
                {"review_mode", pluginsvc::loadReviewMode(d)}};
}

void handleRankConfigGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    apiJson(ctx, rankConfigJson(d));
}

void handleRankConfigPatch(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string err;
    if (req.contains("weights")) {
        if (!req["weights"].is_object()) {
            apiBad(ctx, "weights 必须是对象");
            return;
        }
        json merged = pluginplatform::rankWeightsJson(pluginsvc::loadRankWeights(d));
        for (auto& kv : req["weights"].items()) merged[kv.key()] = kv.value();
        pluginplatform::RankWeights nw;
        if (!pluginplatform::parseRankWeights(merged, nw, err)) {
            apiBad(ctx, err.empty() ? "权重配置不合法" : err);
            return;
        }
        if (!pluginsvc::saveSetting(d, "plugin_rank_weights", merged.dump(),
                                    currentActorSnapshot().username)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "保存权重配置失败");
            return;
        }
    }
    if (req.contains("fallback")) {
        if (!req["fallback"].is_object()) {
            apiBad(ctx, "fallback 必须是对象");
            return;
        }
        json merged = fallbackConfigJson(d);
        static const std::set<std::string> dim_ok = {"hot", "rating", "downloads", "installs",
                                                     "new", "trending"};
        static const std::set<std::string> slot_ok = {"featured", "banner", "kind_top",
                                                      "category_top"};
        for (auto& kv : req["fallback"].items()) {
            if (kv.key() == "limit_max") {
                if (!kv.value().is_number() || (int)kv.value().get<double>() < 1 ||
                    (int)kv.value().get<double>() > 50) {
                    apiBad(ctx, "fallback.limit_max 必须在 1-50");
                    return;
                }
                merged["limit_max"] = (int)kv.value().get<double>();
                continue;
            }
            if (!slot_ok.count(kv.key())) {
                apiBad(ctx, "未知的推荐位补位键: " + kv.key());
                return;
            }
            if (!kv.value().is_string() || !dim_ok.count(kv.value().get<std::string>())) {
                apiBad(ctx, "fallback." + kv.key() + " 取值不合法");
                return;
            }
            merged[kv.key()] = kv.value();
        }
        if (!pluginsvc::saveSetting(d, "plugin_recommend_fallback", merged.dump(),
                                    currentActorSnapshot().username)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "保存补位配置失败");
            return;
        }
    }
    if (req.contains("review_mode")) {
        std::string mode = reqStr(req, "review_mode");
        if (mode != "always" && mode != "trusted") {
            apiBad(ctx, "review_mode 只能是 always/trusted");
            return;
        }
        if (!pluginsvc::saveSetting(d, "plugin_review_mode", mode,
                                    currentActorSnapshot().username)) {
            apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "保存审核模式失败");
            return;
        }
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.rank.config", "update rank config");
    apiJson(ctx, rankConfigJson(d));
}

json recommendationsListFor(const AdminDeps& d, const std::string& slot, const std::string& kind,
                            bool admin_view) {
    json arr = json::array();
    if (admin_view) {
        std::string out;
        if (d.db->pluginRecommendationsList(slot, kind, true, out)) {
            json parsed = json::parse(out, nullptr, false);
            if (parsed.is_array()) arr = parsed;
        }
    } else {
        std::string out;
        if (d.db->pluginRecommendationActive(slot, kind, AdminDb::nowMs(), out)) {
            json parsed = json::parse(out, nullptr, false);
            if (parsed.is_array()) arr = parsed;
        }
    }
    return arr;
}

void handleRecommendationsGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string slot = ctx->param("slot");
    std::string kind = ctx->param("kind");
    if (!kind.empty() && !pluginrepo::validKind(kind)) {
        apiBad(ctx, "kind 只能是 agent/relay/client");
        return;
    }
    bool admin_view = hasPermIn(d, "plugin.moderate") || hasPermIn(d, "plugin.write") ||
                      hasPermIn(d, "plugin.review");
    json items = recommendationsListFor(d, slot, kind, admin_view);
    apiJson(ctx, json{{"items", items}, {"admin", admin_view}});
}

void handleRecommendationAdd(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string slot = reqStr(req, "slot");
    std::string kind = reqStr(req, "kind");
    std::string plugin_id = reqStr(req, "plugin_id");
    static const std::set<std::string> slots = {"featured", "banner", "kind_top",
                                                "category_top"};
    if (!slots.count(slot)) {
        apiBad(ctx, "slot 只能是 featured/banner/kind_top/category_top");
        return;
    }
    if (kind.empty()) kind = "agent";
    if (!pluginrepo::validKind(kind) || !pluginrepo::validId(plugin_id)) {
        apiBad(ctx, "kind/plugin_id 不合法");
        return;
    }
    pluginsvc::Catalog catalog;
    std::string err;
    if (!pluginsvc::loadCatalog(d, catalog, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    const json* p = pluginsvc::findProfile(catalog, kind, plugin_id);
    if (!p) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    long long sort = reqInt(req, "sort", 0);
    long long start_ms = reqInt(req, "start_ms", 0);
    long long end_ms = reqInt(req, "end_ms", 0);
    std::string remark = reqStr(req, "remark");
    long long id = 0;
    if (!d.db->pluginRecommendationAdd(slot, kind, plugin_id, sort, start_ms, end_ms, remark,
                                       currentActorSnapshot().id, id, err)) {
        apiBad(ctx, err.empty() ? "添加推荐失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.recommend.add",
               "slot=" + slot + " " + kind + "/" + plugin_id + " id=" + std::to_string(id));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"id", id}, {"slot", slot}, {"kind", kind},
                                                  {"plugin_id", plugin_id}, {"sort", sort},
                                                  {"start_ms", start_ms}, {"end_ms", end_ms},
                                                  {"remark", remark}}}});
}

void handleRecommendationUpdate(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    std::string out;
    if (!d.db->pluginRecommendationsList("", "", true, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询推荐位失败");
        return;
    }
    json arr = json::parse(out, nullptr, false);
    const json* cur = nullptr;
    if (arr.is_array())
        for (auto& r : arr)
            if (r.is_object() && ji(r, "id") == id) cur = &r;
    if (!cur) {
        apiNotFound(ctx, "推荐不存在");
        return;
    }
    json req = reqBodyObj(ctx);
    long long sort = req.contains("sort") ? reqInt(req, "sort", 0) : ji(*cur, "sort");
    long long start_ms = req.contains("start_ms") ? reqInt(req, "start_ms", 0)
                                                  : ji(*cur, "start_ms");
    long long end_ms = req.contains("end_ms") ? reqInt(req, "end_ms", 0) : ji(*cur, "end_ms");
    std::string remark = req.contains("remark") ? reqStr(req, "remark") : js(*cur, "remark");
    std::string err;
    if (!d.db->pluginRecommendationUpdate(id, sort, start_ms, end_ms, remark, err)) {
        apiBad(ctx, err.empty() ? "更新推荐失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.recommend.update",
               "id=" + std::to_string(id));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"id", id}, {"sort", sort},
                                                  {"start_ms", start_ms}, {"end_ms", end_ms},
                                                  {"remark", remark}}}});
}

void handleRecommendationDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    std::string err;
    if (!d.db->pluginRecommendationDelete(id, err)) {
        apiNotFound(ctx, err.empty() ? "推荐不存在" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.recommend.delete",
               "id=" + std::to_string(id));
    apiJson(ctx, json{{"ok", true}});
}

} // namespace

void AdminServer::registerPluginRankRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/rankings", ::handleRankings);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/recommended", ::handleRecommended);
    onRoute(d, "plugin.moderate|plugin.write", "GET", "/api/v1/plugins/rank-config",
            ::handleRankConfigGet);
    onRoute(d, "plugin.moderate|plugin.write", "PATCH", "/api/v1/plugins/rank-config",
            ::handleRankConfigPatch);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/:kind/:id/similar", ::handleSimilar);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/recommendations",
            ::handleRecommendationsGet);
    onRoute(d, "plugin.moderate|plugin.write", "POST", "/api/v1/plugins/recommendations",
            ::handleRecommendationAdd);
    onRoute(d, "plugin.moderate|plugin.write", "PATCH", "/api/v1/plugins/recommendations/:id",
            ::handleRecommendationUpdate);
    onRoute(d, "plugin.moderate|plugin.write", "DELETE", "/api/v1/plugins/recommendations/:id",
            ::handleRecommendationDelete);
}

#include "plugins/plugin_rank.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

using nlohmann::json;

namespace pluginplatform {
namespace {

double optWeight(const json& j, const char* key, double def, double lo, double hi, std::string& err) {
    if (!j.contains(key)) return def;
    if (!j[key].is_number()) {
        err = std::string("榜单权重 ") + key + " 必须是数字";
        return def;
    }
    double v = j[key].get<double>();
    if (v < lo || v > hi) {
        err = std::string("榜单权重 ") + key + " 超出范围 [" + std::to_string(lo) + "," + std::to_string(hi) + "]";
        return def;
    }
    return v;
}

double normLog(double x, double max_x) {
    if (x <= 0 || max_x <= 0) return 0.0;
    double d = std::log1p(max_x);
    if (d <= 0) return 0.0;
    double v = std::log1p(x) / d;
    return v > 1.0 ? 1.0 : (v < 0 ? 0.0 : v);
}

} // namespace

bool parseRankWeights(const json& j, RankWeights& out, std::string& err) {
    err.clear();
    out = RankWeights();
    if (j.is_null()) return true;
    if (!j.is_object()) {
        err = "榜单权重配置必须是对象";
        return false;
    }
    out.installs_7d = optWeight(j, "installs_7d", out.installs_7d, 0, 1, err);
    out.installs_30d = optWeight(j, "installs_30d", out.installs_30d, 0, 1, err);
    out.downloads_7d = optWeight(j, "downloads_7d", out.downloads_7d, 0, 1, err);
    out.rating = optWeight(j, "rating", out.rating, 0, 1, err);
    out.freshness = optWeight(j, "freshness", out.freshness, 0, 1, err);
    out.success = optWeight(j, "success", out.success, 0, 1, err);
    out.bayes_c = optWeight(j, "bayes_c", out.bayes_c, 0, 1000, err);
    out.bayes_m = optWeight(j, "bayes_m", out.bayes_m, 0, 5, err);
    out.freshness_days = optWeight(j, "freshness_days", out.freshness_days, 1, 3650, err);
    if (!err.empty()) return false;
    double sum = out.installs_7d + out.installs_30d + out.downloads_7d + out.rating + out.freshness + out.success;
    if (sum <= 0) {
        err = "榜单权重之和必须大于 0";
        return false;
    }
    return true;
}

json rankWeightsJson(const RankWeights& w) {
    return json{
        {"installs_7d", w.installs_7d},
        {"installs_30d", w.installs_30d},
        {"downloads_7d", w.downloads_7d},
        {"rating", w.rating},
        {"freshness", w.freshness},
        {"success", w.success},
        {"bayes_c", w.bayes_c},
        {"bayes_m", w.bayes_m},
        {"freshness_days", w.freshness_days},
    };
}

double bayesRating(double sum, double count, double c, double m) {
    if (count < 0) count = 0;
    if (c < 0) c = 0;
    double denom = c + count;
    if (denom <= 0) return m;
    double v = (c * m + sum) / denom;
    if (v < 0) v = 0;
    if (v > 5) v = 5;
    return v;
}

double freshness(long long now_ms, long long updated_ms, double days) {
    if (updated_ms <= 0) return 0.0;
    if (days <= 0) days = 1;
    double age_days = (double)(now_ms > updated_ms ? now_ms - updated_ms : 0) / 86400000.0;
    return std::exp(-age_days / days);
}

double installSuccess(double success, double total) {
    if (success < 0) success = 0;
    if (total < success) total = success;
    return (success + 5.0 * 0.9) / (total + 5.0);
}

double hotScore(const PluginFeatures& f, double max_installs_7d, double max_installs_30d,
                double max_downloads_7d, const RankWeights& w, long long now_ms) {
    double bayes = bayesRating((double)f.rating_sum, (double)f.rating_count, w.bayes_c, w.bayes_m) / 5.0;
    long long ts = f.published_ms > 0 ? f.published_ms : f.updated_ms;
    double fresh = freshness(now_ms, ts, w.freshness_days);
    double success = installSuccess((double)f.install_success_count, (double)f.install_count);
    double i7 = normLog((double)f.installs_7d, max_installs_7d);
    double i30 = normLog((double)f.installs_30d, max_installs_30d);
    double d7 = normLog((double)f.downloads_7d, max_downloads_7d);
    double sumw = w.installs_7d + w.installs_30d + w.downloads_7d + w.rating + w.freshness + w.success;
    if (sumw <= 0) return 0.0;
    double raw = w.installs_7d * i7 + w.installs_30d * i30 + w.downloads_7d * d7 +
                 w.rating * bayes + w.freshness * fresh + w.success * success;
    double score = 100.0 * raw / sumw;
    if (f.state == "deprecated") score *= 0.5;
    if (score < 0) score = 0;
    if (score > 100) score = 100;
    return score;
}

double similarity(const PluginFeatures& a, const PluginFeatures& b, const RankWeights& w,
                  long long now_ms, double hot_b) {
    if (a.kind == b.kind && a.id == b.id) return -1.0;
    std::set<std::string> sa(a.tags.begin(), a.tags.end()), sb(b.tags.begin(), b.tags.end());
    size_t inter = 0;
    for (auto& t : sa)
        if (sb.count(t)) inter++;
    size_t uni = sa.size() + sb.size() - inter;
    double jac = uni > 0 ? (double)inter / (double)uni : 0.0;
    double cat = 0.0;
    if (!a.category.empty() && a.category == b.category) cat = 1.0;
    else if (!a.type.empty() && a.type == b.type) cat = 0.5;
    double hot = hot_b >= 0.0 ? hot_b / 100.0
                              : hotScore(b, (double)std::max(1LL, b.installs_7d),
                                          (double)std::max(1LL, b.installs_30d),
                                          (double)std::max(1LL, b.downloads_7d), w, now_ms) / 100.0;
    double v = 0.5 * jac + 0.2 * cat + 0.3 * hot;
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    return v;
}

std::string similarityReason(const PluginFeatures& a, const PluginFeatures& b) {
    std::set<std::string> sa(a.tags.begin(), a.tags.end()), sb(b.tags.begin(), b.tags.end());
    std::vector<std::string> common;
    for (auto& t : sa)
        if (sb.count(t)) common.push_back(t);
    if (!common.empty()) {
        std::sort(common.begin(), common.end());
        std::string s;
        for (size_t i = 0; i < common.size() && i < 4; ++i) {
            if (!s.empty()) s += ",";
            s += common[i];
        }
        return "同标签: " + s;
    }
    if (!a.category.empty() && a.category == b.category) return "同分类: " + a.category;
    if (!a.type.empty() && a.type == b.type) return "同类型: " + a.type;
    return "热门";
}

std::string fallbackReason(const std::string& dimension) {
    if (dimension == "new") return "新上架";
    if (dimension == "rating") return "高评分";
    if (dimension == "downloads") return "下载热门";
    if (dimension == "installs") return "安装热门";
    if (dimension == "trending") return "近期增长";
    return "近7日热门";
}

double trendingScore(const PluginFeatures& f) {
    double cur = (double)(f.installs_7d + f.downloads_7d);
    double prev = (double)(f.installs_prev7d + f.downloads_prev7d);
    if (prev <= 0) return cur;
    return (cur - prev) / prev;
}

} // namespace pluginplatform

// 插件平台评分/热度/相似度纯函数（无 DB 依赖，供接口与单测共用）。
#pragma once

#include "cpputil/json.hpp"

#include <set>
#include <string>
#include <vector>

namespace pluginplatform {

struct RankWeights {
    double installs_7d = 0.30;
    double installs_30d = 0.15;
    double downloads_7d = 0.15;
    double rating = 0.20;
    double freshness = 0.10;
    double success = 0.10;
    double bayes_c = 5.0;
    double bayes_m = 4.0;
    double freshness_days = 60.0;
};

bool parseRankWeights(const nlohmann::json& j, RankWeights& out, std::string& err);
nlohmann::json rankWeightsJson(const RankWeights& w);

struct PluginFeatures {
    std::string kind;
    std::string id;
    std::string type;
    std::string category;
    std::string latest_version;
    std::string state = "published";
    long long updated_ms = 0;
    long long published_ms = 0;
    long long rating_sum = 0;
    long long rating_count = 0;
    long long download_count = 0;
    long long install_count = 0;
    long long install_success_count = 0;
    long long view_count = 0;
    long long installs_7d = 0;
    long long installs_30d = 0;
    long long downloads_7d = 0;
    long long installs_prev7d = 0;
    long long downloads_prev7d = 0;
    std::vector<std::string> tags;  // tags ∪ keywords
};

// 贝叶斯评分：sum/count 平滑到先验 m（权重 c）
double bayesRating(double sum, double count, double c, double m);
// 新鲜度：exp(-days/scale)
double freshness(long long now_ms, long long updated_ms, double days);
// 安装成功率（先验 0.9 / 5 次平滑）
double installSuccess(double success, double total);
// 综合热度 0..100；max_* 为候选集该指标最大值
double hotScore(const PluginFeatures& f, double max_installs_7d, double max_installs_30d,
                double max_downloads_7d, const RankWeights& w, long long now_ms);
// 先例化相似度 0..1（标签 Jaccard 0.5 + 分类/类型 0.2 + 热度 0.3）
double similarity(const PluginFeatures& a, const PluginFeatures& b, const RankWeights& w,
                  long long now_ms, double hot_b = -1.0);
// 相似原因（取贡献最大项）
std::string similarityReason(const PluginFeatures& a, const PluginFeatures& b);
// 推荐补位原因
std::string fallbackReason(const std::string& dimension);
// 7 日趋势：相对前 7 日增长率；无前值按绝对值
double trendingScore(const PluginFeatures& f);

} // namespace pluginplatform

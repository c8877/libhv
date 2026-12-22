// 插件开放平台纯函数单测：元数据 v2 校验、标签规范化、README、SemVer、榜单/相似度算法。
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "cpputil/json.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_rank.hpp"

using nlohmann::json;
using namespace pluginplatform;

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s\n", msg); ++failures; } \
    else { printf("PASS %s\n", msg); } \
} while (0)

static bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

static Taxonomy seedTax() {
    Taxonomy tax;
    for (auto& t : defaultTypes()) tax.types.push_back(t.key);
    for (auto& c : defaultCategories()) tax.cat_type[c.key] = c.type;
    return tax;
}

static json validMeta() {
    return json{
        {"schema", 2}, {"id", "demo"}, {"kind", "agent"}, {"name", "演示"},
        {"version", "1.2.0"}, {"arch", "all"}, {"description", "演示插件"},
        {"publisher", "official"}, {"type", "ops"}, {"category", "service"},
        {"license", "MIT"}, {"tags", json::array({"SystemD", "日志", "日志"})},
        {"keywords", json::array({"service", "journal"})},
        {"changelog", "首个版本"}};
}

static void testMeta() {
    CHECK(defaultTypes().size() == 7, "默认类型 7 个");
    CHECK(defaultCategories().size() == 16, "默认分类 16 个");
    Taxonomy tax = seedTax();
    std::string err;
    json mf = validMeta();
    CHECK(prepareMeta(mf, tax, true, err), "合法元数据通过");
    CHECK(mf["tags"].size() == 2 && mf["tags"][0] == "systemd" && mf["tags"][1] == "日志",
          "tags 规范化去重");
    CHECK(mf["host_min"] == "1.5.0", "host_min 补默认值");
    CHECK(mf["schema"] == 2, "schema 保持 2");

    json bad = validMeta();
    bad.erase("schema");
    CHECK(!prepareMeta(bad, tax, true, err), "缺 schema 被拒");
    bad = validMeta();
    bad["type"] = "unknown";
    CHECK(!prepareMeta(bad, tax, true, err), "未知 type 被拒");
    bad = validMeta();
    bad["type"] = "ops";
    bad["category"] = "dns";
    CHECK(!prepareMeta(bad, tax, true, err), "category 不属于 type 被拒");
    bad = validMeta();
    bad["homepage"] = "ftp://x";
    CHECK(!prepareMeta(bad, tax, true, err), "非 http(s) 主页被拒");
    bad = validMeta();
    bad["changelog"] = "";
    CHECK(!prepareMeta(bad, tax, true, err), "require_changelog 缺 changelog 被拒");
    CHECK(prepareMeta(bad, tax, false, err), "非必填时缺 changelog 可通过");

    CHECK(validDevkey("official") && validDevkey("a1-b2"), "合法 devkey");
    CHECK(!validDevkey("A1") && !validDevkey("1abc") && !validDevkey("x"), "非法 devkey");

    std::string norm;
    CHECK(normalizeTag("  SystemD  Logs ", norm) && norm == "systemd-logs",
          "标签空白折叠 + 小写");
    CHECK(normalizeTag("日志", norm) && norm == "日志", "中文标签保留");
    CHECK(!normalizeTag("a", norm) && !normalizeTag("bad/char", norm), "非法标签被拒");
    json arr = json::array();
    for (int i = 0; i < 9; ++i) arr.push_back("tag" + std::to_string(i));
    json out;
    CHECK(!normalizeTagList(arr, 8, out, err), "tags 超过 8 个被拒");
    CHECK(normalizeTagList(json::array({"A1", "a1", "bb"}), 8, out, err) && out.size() == 2,
          "标签去重");

    CHECK(validSemver("1.2.3") && validSemver("1.2.3-rc.1") && validSemver("1.2.3+build.5"),
          "合法 SemVer");
    CHECK(!validSemver("v1.2.3") && !validSemver("1.2") && !validSemver("01.2.3"),
          "非法 SemVer 被拒");
    CHECK(compareSemver("1.10.0", "1.9.9") > 0, "SemVer 数值段比较");
    CHECK(compareSemver("1.2.3-rc1", "1.2.3") < 0, "预发布低于正式版");
    CHECK(compareSemver("1.2.3+a", "1.2.3+b") == 0, "build 元数据不参与比较");

    std::string doc = "# Demo\n\n说明\n\n## 功能\nxx\n\n## 操作\n- a\n\n## 权限与影响\n无\n";
    CHECK(validateReadme(doc, true, err), "README 合法");
    CHECK(!validateReadme("no title\n## a\n## b", false, err), "README 缺一级标题被拒");
    CHECK(!validateReadme("# T\n只有一节", false, err), "README 少分节被拒");
    CHECK(!validateReadme("# T\n\n## 功能\nx\n\n## 权限与影响\ny\n", true, err),
          "有 ops 时缺操作章节被拒");
}

static void testRank() {
    CHECK(near(bayesRating(0, 0, 5, 4.0), 4.0), "无评分贝叶斯=先验");
    CHECK(near(bayesRating(25, 5, 5, 4.0), 4.5), "5 星×5 贝叶斯平滑");
    CHECK(near(installSuccess(0, 0), 0.9), "无安装默认成功率 0.9");
    CHECK(near(freshness(1000000, 1000000, 60), 1.0), "刚更新新鲜度=1");
    CHECK(near(freshness(60LL * 86400000, 0, 60), 0.0, 1e-3), "无更新时间新鲜度=0");

    RankWeights w;
    PluginFeatures f;
    f.kind = "agent"; f.id = "a"; f.type = "ops"; f.category = "service";
    f.state = "published"; f.updated_ms = 1000; f.published_ms = 1000;
    f.rating_sum = 0; f.rating_count = 0;
    double hs0 = hotScore(f, 0, 0, 0, w, 1000);
    CHECK(hs0 > 30 && hs0 < 40, "零指标基础热度在合理范围");
    f.state = "deprecated";
    CHECK(near(hotScore(f, 0, 0, 0, w, 1000), hs0 * 0.5), "deprecated 热度减半");
    f.state = "published";
    f.installs_7d = 10; f.installs_30d = 20; f.downloads_7d = 30;
    double hs1 = hotScore(f, 10, 20, 30, w, 1000);
    CHECK(hs1 > hs0, "有指标热度升高");
    CHECK(hs1 <= 100.0, "热度不超过 100");

    PluginFeatures a, b;
    a.kind = "agent"; a.id = "a"; a.tags = {"systemd", "日志"}; a.type = "ops"; a.category = "service";
    b.kind = "agent"; b.id = "b"; b.tags = {"systemd", "日志", "journal"}; b.type = "other";
    b.category = "service";
    a.installs_7d = 10; b.installs_7d = 5;
    CHECK(similarity(a, a, w, 1000) < 0, "自身相似度 -1");
    double sim = similarity(a, b, w, 1000, 60.0);
    CHECK(sim > 0.6 && sim <= 1.0, "共同标签相似度高");
    CHECK(similarityReason(a, b).find("同标签") == 0, "相似原因优先同标签");
    PluginFeatures d1 = a, d2 = b;
    d2.tags.clear();
    d2.category = "service";
    CHECK(similarityReason(d1, d2).find("同分类") == 0, "无共同标签取同分类");
    d2.category = "other";
    d2.type = "ops";
    CHECK(similarityReason(d1, d2).find("同类型") == 0, "再取同类型");
    CHECK(fallbackReason("new") == "新上架" && fallbackReason("hot") == "近7日热门",
          "补位原因文案");

    PluginFeatures t;
    t.installs_7d = 12; t.downloads_7d = 8; t.installs_prev7d = 10;
    CHECK(near(trendingScore(t), 1.0), "趋势增长率");
    t.installs_prev7d = 0;
    CHECK(near(trendingScore(t), 20.0), "无上期按绝对值兜底");

    std::string err;
    RankWeights pw;
    CHECK(parseRankWeights(json{{"installs_7d", 0.5}}, pw, err), "权重部分字段可解析");
    CHECK(near(pw.installs_7d, 0.5) && near(pw.rating, 0.20), "缺省字段保留默认");
    CHECK(!parseRankWeights(json{{"installs_7d", 2.0}}, pw, err), "权重超出 [0,1] 被拒");
    CHECK(!parseRankWeights(json{{"installs_7d", 0}, {"installs_30d", 0}, {"downloads_7d", 0},
                                 {"rating", 0}, {"freshness", 0}, {"success", 0}}, pw, err),
          "权重和<=0 被拒");
    json wj = rankWeightsJson(RankWeights());
    RankWeights round;
    CHECK(parseRankWeights(wj, round, err) && near(round.bayes_m, 4.0), "权重往返一致");
}

int main() {
    testMeta();
    testRank();
    if (failures == 0) printf("\nALL PASS\n");
    else printf("\n%d FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}

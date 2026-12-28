// 插件开放平台共享服务层：装载目录快照（档案/版本/统计/指标/开发者/仓库）、
// 构造列表/详情项、热度排序与权限范围判断。纯内存计算，DB 访问统一走 AdminDb。
#pragma once

#include "core/admin_types.hpp"
#include "core/admin_db.hpp"
#include "plugins/plugin_meta.hpp"
#include "plugins/plugin_rank.hpp"
#include "plugins/plugin_repo.hpp"

#include <map>
#include <string>
#include <vector>

namespace pluginsvc {

std::string pluginKey(const std::string& kind, const std::string& id);
std::string versionKey(const std::string& kind, const std::string& id, const std::string& version,
                       const std::string& arch);
std::string utcDayOffset(int offset_days);
bool imageMeta(const std::string& body, const std::string& mime, int& width, int& height);
bool validReviewAnnotations(const nlohmann::json& annotations);
void appendVisionImage(nlohmann::json& parts, size_t number, const nlohmann::json& evidence,
                       const AdminDb::ReviewImage& image);

struct Win {
    long long installs_7d = 0;
    long long installs_30d = 0;
    long long downloads_7d = 0;
    long long downloads_30d = 0;
    long long installs_prev7d = 0;
    long long downloads_prev7d = 0;
};

struct Catalog {
    nlohmann::json taxonomy = nlohmann::json::object();
    std::map<std::string, nlohmann::json> dev_by_id;
    std::map<std::string, nlohmann::json> dev_by_key;
    std::map<std::string, nlohmann::json> profiles;   // key kind/id
    std::map<std::string, std::vector<nlohmann::json>> versions;  // key kind/id
    std::map<std::string, nlohmann::json> version_by_key;  // kind/id/ver/arch
    std::map<std::string, nlohmann::json> stats;      // key kind/id
    std::map<std::string, Win> windows;               // key kind/id
    std::map<std::string, bool> repo_has;             // kind/id/ver/arch -> lib exists
    std::map<std::string, bool> repo_doc;             // kind/id/ver/arch -> README exists
    std::map<std::string, bool> repo_pkg;             // kind/id/ver/arch -> tar.gz exists
    std::map<std::string, pluginrepo::Pkg> repo_pkgs;  // kind/id/ver/arch -> 仓库文件信息
    std::map<std::string, std::vector<nlohmann::json>> recommendations;  // key kind/id -> active manual
};

// 装载目录快照；会把仓库里未入库的历史版本回填为 official 的 published 记录。
bool loadCatalog(const AdminDeps& d, Catalog& c, std::string& err);

const nlohmann::json* findProfile(const Catalog& c, const std::string& kind, const std::string& id);
const nlohmann::json* findDev(const Catalog& c, long long dev_id);
std::string devkeyOfProfile(const Catalog& c, const nlohmann::json& profile);
std::string profileText(const Catalog& c, const std::string& kind, const std::string& id,
                        const char* key, const std::string& def = std::string());

pluginplatform::RankWeights loadRankWeights(const AdminDeps& d);
std::map<std::string, std::string> loadFallbackDims(const AdminDeps& d);
int fallbackLimitMax(const AdminDeps& d);
std::string loadReviewMode(const AdminDeps& d);
bool saveSetting(const AdminDeps& d, const std::string& key, const std::string& val,
                 const std::string& by);

pluginplatform::PluginFeatures featuresOf(const Catalog& c, const std::string& kind,
                                          const std::string& id);
nlohmann::json buildItem(const Catalog& c, const std::string& kind, const std::string& id,
                         double hot_score, bool include_versions, bool include_all_versions);
std::vector<std::string> buildBadges(const Catalog& c, const std::string& kind, const std::string& id,
                                     const nlohmann::json& profile, long long now_ms);
nlohmann::json versionsJson(const Catalog& c, const std::string& kind, const std::string& id,
                            bool include_all_versions, const std::string& state_filter = std::string());
double hotScoreOf(const Catalog& c, const std::string& kind, const std::string& id,
                  const pluginplatform::RankWeights& w,
                  const std::vector<std::pair<std::string, std::string>>& candidates,
                  long long now_ms);
nlohmann::json statsJson(const Catalog& c, const std::string& kind, const std::string& id,
                         double hot_score);

struct ActorScope {
    long long user_id = 0;
    std::string username;
    std::string role;
    bool super = false;      // plugin.write
    bool reviewer = false;   // plugin.review 或 plugin.write
    bool publisher = false;  // plugin.publish
    bool developer_admin = false;  // plugin.developer
    bool moderate = false;   // plugin.moderate
    std::vector<long long> dev_ids;
    bool inDev(long long dev_id) const;
};
ActorScope actorScope(const AdminDeps& d);
bool profileVisiblePublic(const nlohmann::json& profile);
bool profileVisibleTo(const ActorScope& s, const nlohmann::json& profile);

struct RankEntry {
    std::string kind;
    std::string id;
    pluginplatform::PluginFeatures f;
    long long w_downloads = 0;
    long long w_installs = 0;
};
void computeHotScores(std::vector<RankEntry>& v, const pluginplatform::RankWeights& w,
                      long long now_ms, std::vector<double>& out);
void sortRankEntries(std::vector<RankEntry>& v, const std::string& dimension,
                     const pluginplatform::RankWeights& w, long long now_ms);

}  // namespace pluginsvc

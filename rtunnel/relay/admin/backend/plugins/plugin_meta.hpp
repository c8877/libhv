// 插件开放平台：元数据 v2、开发者/发布/状态常量与纯校验函数（无 DB/网络依赖）。
#pragma once

#include "cpputil/json.hpp"

#include <map>
#include <string>
#include <vector>

namespace pluginplatform {

struct TypeSeed {
    const char* key;
    const char* name;
    const char* desc;
};

struct CategorySeed {
    const char* key;
    const char* type;
    const char* name;
};

const std::vector<TypeSeed>& defaultTypes();
const std::vector<CategorySeed>& defaultCategories();

struct Taxonomy {
    std::vector<std::string> types;
    std::map<std::string, std::string> cat_type;  // category -> type_key
};

// 插件生命周期状态（plugin_versions.state）
static const char* const kStatePending = "pending";
static const char* const kStatePublished = "published";
static const char* const kStateRejected = "rejected";
static const char* const kStateUnlisted = "unlisted";
static const char* const kStateDeprecated = "deprecated";

bool validState(const std::string& s);
bool validStateIcon(const std::string& s);
bool validDevkey(const std::string& s);
bool validSemver(const std::string& v);
// SemVer 比较：a<b 返回负，相等 0，a>b 正（pre-release 低于正式版）
int compareSemver(const std::string& a, const std::string& b);
bool validUrl(const std::string& url);
// 规范化单个标签：去空白、转小写、合并空白/下划线为 -；不合法返回 false。
bool normalizeTag(const std::string& raw, std::string& out);
// 规范化标签/关键词数组（去重、数量上限）。
bool normalizeTagList(const nlohmann::json& arr, size_t max_n, nlohmann::json& out, std::string& err);
// 校验 README 文档：非空 <=256KB、# 标题、至少两个 ## 分节；有操作时含操作/op 章节。
bool validateReadme(const std::string& doc, bool has_ops, std::string& err);
// 校验并规范化 plugin.json v2（就地写入 tags/keywords/schema/host_min 缺省值）。
bool prepareMeta(nlohmann::json& mf, const Taxonomy& tax, bool require_changelog, std::string& err);

} // namespace pluginplatform

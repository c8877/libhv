// 插件开放平台：类型/功能分类字典、标签别名与标签合并。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "plugins/plugin_meta.hpp"

#include "common/url_encoding.hpp"
#include "cpputil/json.hpp"

#include <cstdlib>
#include <string>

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

bool jb(const json& j, const char* k, bool def = false) {
    if (!j.is_object() || !j.contains(k)) return def;
    if (j[k].is_boolean()) return j[k].get<bool>();
    if (j[k].is_number()) return j[k].get<double>() != 0;
    return def;
}

json taxonomyDoc(const AdminDeps& d, bool& ok) {
    std::string out;
    ok = d.db->pluginTaxonomyJson(out);
    json j = json::parse(out, nullptr, false);
    return j.is_object() ? j : json::object();
}

void handleTaxonomyGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string out;
    if (!d.db->pluginTaxonomyJson(out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询字典失败");
        return;
    }
    ctx->send(out);
}

void handleTypeUpsert(const AdminDeps& d, const HttpContextPtr& ctx, bool is_patch) {
    json req = reqBodyObj(ctx);
    std::string key = is_patch ? ctx->param("key") : reqStr(req, "key");
    if (is_patch) key = urlDecode(key);
    bool ok = false;
    json cur = taxonomyDoc(d, ok);
    const json* found = nullptr;
    for (auto& t : cur.value("types", json::array()))
        if (t.is_object() && js(t, "key") == key) found = &t;
    if (is_patch && !found) {
        apiNotFound(ctx, "类型不存在");
        return;
    }
    if (!is_patch && found) {
        apiBad(ctx, "类型已存在: " + key);
        return;
    }
    std::string name = req.contains("name") && req["name"].is_string()
                           ? req["name"].get<std::string>()
                           : (found ? js(*found, "name") : std::string());
    std::string desc = req.contains("description") && req["description"].is_string()
                           ? req["description"].get<std::string>()
                           : (found ? js(*found, "description") : std::string());
    int sort = req.contains("sort") ? (int)reqInt(req, "sort", 0)
                                    : (found ? (int)ji(*found, "sort") : 0);
    int enabled = req.contains("enabled") ? (reqBool(req, "enabled", true) ? 1 : 0)
                                          : (found ? (jb(*found, "enabled", true) ? 1 : 0) : 1);
    if (name.empty()) {
        apiBad(ctx, "name 不能为空");
        return;
    }
    std::string err;
    if (!d.db->pluginTaxonomyUpsertType(key, name, desc, sort, enabled, err)) {
        apiBad(ctx, err.empty() ? "写类型失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.taxonomy.type.upsert",
               "type=" + key + " name=" + name + " enabled=" + std::to_string(enabled));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"key", key}, {"name", name},
                                                  {"description", desc}, {"sort", sort},
                                                  {"enabled", enabled != 0}}}});
}

void handleCategoryUpsert(const AdminDeps& d, const HttpContextPtr& ctx, bool is_patch) {
    json req = reqBodyObj(ctx);
    std::string key = is_patch ? urlDecode(ctx->param("key")) : reqStr(req, "key");
    bool ok = false;
    json cur = taxonomyDoc(d, ok);
    const json* found = nullptr;
    for (auto& t : cur.value("categories", json::array()))
        if (t.is_object() && js(t, "key") == key) found = &t;
    if (is_patch && !found) {
        apiNotFound(ctx, "分类不存在");
        return;
    }
    if (!is_patch && found) {
        apiBad(ctx, "分类已存在: " + key);
        return;
    }
    std::string type_key = req.contains("type_key") && req["type_key"].is_string()
                               ? req["type_key"].get<std::string>()
                               : (found ? js(*found, "type_key") : std::string());
    std::string name = req.contains("name") && req["name"].is_string()
                           ? req["name"].get<std::string>()
                           : (found ? js(*found, "name") : std::string());
    std::string desc = req.contains("description") && req["description"].is_string()
                           ? req["description"].get<std::string>()
                           : (found ? js(*found, "description") : std::string());
    int sort = req.contains("sort") ? (int)reqInt(req, "sort", 0)
                                    : (found ? (int)ji(*found, "sort") : 0);
    int enabled = req.contains("enabled") ? (reqBool(req, "enabled", true) ? 1 : 0)
                                          : (found ? (jb(*found, "enabled", true) ? 1 : 0) : 1);
    if (name.empty() || type_key.empty()) {
        apiBad(ctx, "type_key/name 不能为空");
        return;
    }
    std::string err;
    if (!d.db->pluginTaxonomyUpsertCategory(key, type_key, name, desc, sort, enabled, err)) {
        apiBad(ctx, err.empty() ? "写分类失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.taxonomy.category.upsert",
               "category=" + key + " type=" + type_key + " name=" + name);
    apiJson(ctx, json{{"ok", true}, {"data", json{{"key", key}, {"type_key", type_key},
                                                  {"name", name}, {"description", desc},
                                                  {"sort", sort}, {"enabled", enabled != 0}}}});
}

void handleTagMerge(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string from_raw = reqStr(req, "from"), to_raw = reqStr(req, "to");
    std::string from, to, err;
    if (!pluginplatform::normalizeTag(from_raw, from) ||
        !pluginplatform::normalizeTag(to_raw, to)) {
        apiBad(ctx, "from/to 必须是合法标签（2-20 字符）");
        return;
    }
    if (from == to) {
        apiBad(ctx, "from 与 to 不能相同");
        return;
    }
    if (!d.db->pluginTagMerge(from, to, err)) {
        apiBad(ctx, err.empty() ? "合并标签失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.tag.merge",
               "merge " + from + " -> " + to);
    apiJson(ctx, json{{"ok", true}, {"data", json{{"from", from}, {"to", to}}}});
}

void handleTagAliasAdd(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string alias_raw = reqStr(req, "alias"), tag_raw = reqStr(req, "tag");
    std::string alias, tag, err;
    if (!pluginplatform::normalizeTag(alias_raw, alias) ||
        !pluginplatform::normalizeTag(tag_raw, tag)) {
        apiBad(ctx, "alias/tag 必须是合法标签（2-20 字符）");
        return;
    }
    if (alias == tag) {
        apiBad(ctx, "alias 与 tag 不能相同");
        return;
    }
    if (!d.db->pluginTagAliasAdd(alias, tag, err)) {
        apiBad(ctx, err.empty() ? "添加别名失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.tag.alias.add",
               "alias=" + alias + " tag=" + tag);
    apiJson(ctx, json{{"ok", true}, {"data", json{{"alias", alias}, {"tag", tag}}}});
}

void handleTagAliasDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string alias = urlDecode(ctx->param("alias"));
    std::string norm;
    if (!pluginplatform::normalizeTag(alias, norm)) {
        apiBad(ctx, "alias 不合法");
        return;
    }
    std::string err;
    if (!d.db->pluginTagAliasDelete(norm, err)) {
        apiNotFound(ctx, err.empty() ? "别名不存在" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.tag.alias.delete",
               "alias=" + norm);
    apiJson(ctx, json{{"ok", true}});
}

} // namespace

void AdminServer::registerPluginTaxonomyRoutes() {
    AdminDeps d = deps();
    // 静态路径先于 /:kind/:id
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/taxonomy", ::handleTaxonomyGet);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-taxonomy", ::handleTaxonomyGet);
    onRoute(d, "plugin.moderate|plugin.write", "POST", "/api/v1/plugin-taxonomy/types",
            [](const AdminDeps& dd, const HttpContextPtr& c) { ::handleTypeUpsert(dd, c, false); });
    onRoute(d, "plugin.moderate|plugin.write", "PATCH", "/api/v1/plugin-taxonomy/types/:key",
            [](const AdminDeps& dd, const HttpContextPtr& c) { ::handleTypeUpsert(dd, c, true); });
    onRoute(d, "plugin.moderate|plugin.write", "POST", "/api/v1/plugin-taxonomy/categories",
            [](const AdminDeps& dd, const HttpContextPtr& c) { ::handleCategoryUpsert(dd, c, false); });
    onRoute(d, "plugin.moderate|plugin.write", "PATCH",
            "/api/v1/plugin-taxonomy/categories/:key",
            [](const AdminDeps& dd, const HttpContextPtr& c) {
                ::handleCategoryUpsert(dd, c, true);
            });
    onRoute(d, "plugin.moderate|plugin.write", "POST", "/api/v1/plugin-taxonomy/tags/merge",
            ::handleTagMerge);
    onRoute(d, "plugin.moderate|plugin.write", "POST", "/api/v1/plugin-taxonomy/aliases",
            ::handleTagAliasAdd);
    onRoute(d, "plugin.moderate|plugin.write", "DELETE",
            "/api/v1/plugin-taxonomy/aliases/:alias", ::handleTagAliasDelete);
}

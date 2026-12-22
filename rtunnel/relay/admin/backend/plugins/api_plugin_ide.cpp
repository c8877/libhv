// 插件 IDE：三类宿主框架目录、表单规格分析预览、项目草稿 CRUD 与项目包下载。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "plugins/plugin_ide.hpp"
#include "common/sha256.hpp"

#include "cpputil/json.hpp"

#include <cstdlib>
#include <string>
#include <vector>

using nlohmann::json;

namespace {

std::string js(const json& j, const char* k, const std::string& def = std::string()) {
    if (!j.is_object()) return def;
    auto it = j.find(k);
    return it != j.end() && it->is_string() ? it->get<std::string>() : def;
}

bool jb(const json& j, const char* k, bool def = false) {
    if (!j.is_object() || !j.contains(k)) return def;
    if (j[k].is_boolean()) return j[k].get<bool>();
    if (j[k].is_number()) return j[k].get<double>() != 0;
    return def;
}

bool canManageAll(const AdminDeps& d, const AdminActor& a) {
    return a.super || hasPermIn(d, "plugin.write") || a.id == 0;
}

bool loadTaxonomy(const AdminDeps& d, pluginplatform::Taxonomy& tax) {
    std::string out;
    if (!d.db->pluginTaxonomyJson(out)) return false;
    json j = json::parse(out, nullptr, false);
    if (!j.is_object()) return false;
    if (j.contains("types") && j["types"].is_array()) {
        for (const auto& t : j["types"]) {
            if (!t.is_object() || !jb(t, "enabled", true)) continue;
            std::string key = js(t, "key");
            if (!key.empty()) tax.types.push_back(key);
        }
    }
    if (j.contains("categories") && j["categories"].is_array()) {
        for (const auto& c : j["categories"]) {
            if (!c.is_object() || !jb(c, "enabled", true)) continue;
            std::string key = js(c, "key");
            if (!key.empty()) tax.cat_type[key] = js(c, "type_key");
        }
    }
    return true;
}

json filesJson(const std::vector<pluginide::File>& files) {
    json arr = json::array();
    for (const auto& f : files) {
        arr.push_back(json{{"path", f.path}, {"content", f.content}, {"mode", f.mode},
                           {"lang", f.lang}, {"size", (long long)f.content.size()}});
    }
    return arr;
}

bool loadProject(const AdminDeps& d, long long id, json& p, bool& found) {
    found = false;
    std::string out;
    bool ok = d.db->pluginIdeProjectGet(id, out, found);
    if (!ok) return false;
    if (!found) return true;
    p = json::parse(out, nullptr, false);
    return p.is_object();
}

bool projectAllowed(const AdminDeps& d, const AdminActor& a, const json& p) {
    if (canManageAll(d, a)) return true;
    long long owner = p.value("owner_user_id", 0LL);
    return a.id > 0 && owner == a.id;
}

long long projectId(const HttpContextPtr& ctx) {
    return atoll(ctx->param("id").c_str());
}

void handleHosts(const AdminDeps& d, const HttpContextPtr& ctx) {
    (void)d;
    apiJson(ctx, json{{"ok", true}, {"data", pluginide::hostCatalog()}});
}

void handleAnalyze(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    json raw = (req.contains("spec") && req["spec"].is_object()) ? req["spec"] : req;
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, err.empty() ? "spec 校验失败" : err);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"spec", spec}, {"analysis", analysis},
                                    {"files", filesJson(files)}}}});
}

void handleProjectsList(const AdminDeps& d, const HttpContextPtr& ctx) {
    AdminActor a = currentActorSnapshot();
    long long owner = 0;
    if (!canManageAll(d, a)) owner = a.id;
    int page = atoi(ctx->param("page").c_str());
    int page_size = atoi(ctx->param("page_size").c_str());
    if (page < 1) page = 1;
    if (page_size < 1) page_size = 10;
    if (page_size > 100) page_size = 100;
    std::string out;
    if (!d.db->pluginIdeProjectList(ctx->param("q"), ctx->param("kind"), owner, page, page_size, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询项目列表失败");
        return;
    }
    json j = json::parse(out, nullptr, false);
    apiJson(ctx, json{{"ok", true}, {"data", j.is_object() ? j : json::object()}});
}

void handleProjectCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    json raw = (req.contains("spec") && req["spec"].is_object()) ? req["spec"] : req;
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, err.empty() ? "spec 校验失败" : err);
        return;
    }
    std::string plugin_id = spec["plugin"].value("id", std::string());
    std::string kind = spec.value("kind", std::string("agent"));
    std::string project_name = reqStr(req, "project_name");
    if (project_name.empty()) {
        std::string nm = js(spec["plugin"], "name");
        project_name = nm.empty() ? plugin_id : nm;
    }
    AdminActor a = currentActorSnapshot();
    long long id = 0;
    if (!d.db->pluginIdeProjectCreate(a.id, a.username, kind, plugin_id, project_name, spec.dump(),
                                      id, err)) {
        apiBad(ctx, err.empty() ? "创建 IDE 项目失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.create",
               "id=" + std::to_string(id) + " plugin=" + kind + "/" + plugin_id +
                   " name=" + project_name);
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"id", id}, {"kind", kind}, {"plugin_id", plugin_id},
                                    {"project_name", project_name}, {"spec", spec},
                                    {"analysis", analysis}}}});
}

void handleProjectGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权访问该项目");
        return;
    }
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json stored = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(stored, tax, spec, analysis, err)) {
        apiBad(ctx, "已保存的 spec 不再通过校验: " + err);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    json data{{"id", p.value("id", 0LL)},
              {"owner_user_id", p.value("owner_user_id", 0LL)},
              {"owner_username", js(p, "owner_username")},
              {"kind", spec.value("kind", std::string("agent"))},
              {"plugin_id", spec["plugin"].value("id", std::string())},
              {"project_name", js(p, "project_name")},
              {"created_ms", p.value("created_ms", 0LL)},
              {"updated_ms", p.value("updated_ms", 0LL)},
              {"spec", spec},
              {"analysis", analysis},
              {"files", filesJson(files)}};
    apiJson(ctx, json{{"ok", true}, {"data", data}});
}

void handleProjectUpdate(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权修改该项目");
        return;
    }
    json req = reqBodyObj(ctx);
    json raw;
    if (req.contains("spec") && req["spec"].is_object()) raw = req["spec"];
    else if (req.contains("plugin") || req.contains("ops") || req.contains("ui") ||
             req.contains("requirements"))
        raw = req;
    else raw = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, err.empty() ? "spec 校验失败" : err);
        return;
    }
    std::string plugin_id = spec["plugin"].value("id", std::string());
    std::string kind = spec.value("kind", std::string("agent"));
    std::string project_name = req.contains("project_name") ? reqStr(req, "project_name")
                                                             : js(p, "project_name");
    if (project_name.empty()) {
        std::string nm = js(spec["plugin"], "name");
        project_name = nm.empty() ? plugin_id : nm;
    }
    if (!d.db->pluginIdeProjectUpdate(id, kind, plugin_id, project_name, spec.dump(), err)) {
        if (err == "项目不存在") apiNotFound(ctx, err);
        else apiBad(ctx, err.empty() ? "更新 IDE 项目失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.update",
               "id=" + std::to_string(id) + " plugin=" + kind + "/" + plugin_id +
                   " name=" + project_name);
    apiJson(ctx, json{{"ok", true},
                      {"data", json{{"id", id}, {"kind", kind}, {"plugin_id", plugin_id},
                                    {"project_name", project_name}, {"spec", spec},
                                    {"analysis", analysis}}}});
}

void handleProjectDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权删除该项目");
        return;
    }
    std::string err;
    if (!d.db->pluginIdeProjectDelete(id, err)) {
        if (err == "项目不存在") apiNotFound(ctx, err);
        else apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "删除失败" : err);
        return;
    }
    writeAudit(d, a.username, "plugin.ide.delete",
               "id=" + std::to_string(id) + " plugin=" + js(p, "kind") + "/" + js(p, "plugin_id") +
                   " name=" + js(p, "project_name"));
    apiJson(ctx, json{{"ok", true}, {"data", json{{"id", id}}}});
}

void handleProjectDownload(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = projectId(ctx);
    if (id <= 0) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    AdminActor a = currentActorSnapshot();
    json p;
    bool found = false;
    if (!loadProject(d, id, p, found)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取项目失败");
        return;
    }
    if (!found) {
        apiNotFound(ctx, "项目不存在");
        return;
    }
    if (!projectAllowed(d, a, p)) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "无权下载该项目");
        return;
    }
    pluginplatform::Taxonomy tax;
    if (!loadTaxonomy(d, tax)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "读取插件字典失败");
        return;
    }
    json raw = p.contains("spec") && p["spec"].is_object() ? p["spec"] : json::object();
    json spec, analysis;
    std::string err;
    if (!pluginide::normalizeSpec(raw, tax, spec, analysis, err)) {
        apiBad(ctx, "项目 spec 校验失败: " + err);
        return;
    }
    std::vector<pluginide::File> files;
    if (!pluginide::generateFiles(spec, analysis, files, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "生成模板失败" : err);
        return;
    }
    std::string plugin_id = spec["plugin"].value("id", std::string());
    std::string tar_gz, filename;
    if (!pluginide::packageProject(plugin_id, files, tar_gz, filename, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "打包失败" : err);
        return;
    }
    std::string sha = rtutil::sha256Hex(tar_gz);
    ctx->response->content_type = APPLICATION_OCTET_STREAM;
    ctx->response->headers["Content-Type"] = "application/gzip";
    ctx->response->headers["Content-Disposition"] = "attachment; filename=\"" + filename + "\"";
    ctx->response->headers["X-Package-SHA256"] = sha;
    ctx->response->headers["Cache-Control"] = "no-store";
    ctx->send(tar_gz);
    writeAudit(d, a.username, "plugin.ide.download",
               "id=" + std::to_string(id) + " plugin=" + js(p, "kind") + "/" + plugin_id +
                   " file=" + filename + " sha256=" + sha);
}

} // namespace

void AdminServer::registerPluginIdeRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/hosts", ::handleHosts);
    onRoute(d, "plugin.read", "POST", "/api/v1/plugin-ide/analyze", ::handleAnalyze);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects", ::handleProjectsList);
    onRoute(d, "plugin.publish|plugin.write", "POST", "/api/v1/plugin-ide/projects",
            ::handleProjectCreate);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id", ::handleProjectGet);
    onRoute(d, "plugin.publish|plugin.write", "PATCH", "/api/v1/plugin-ide/projects/:id",
            ::handleProjectUpdate);
    onRoute(d, "plugin.publish|plugin.write", "DELETE", "/api/v1/plugin-ide/projects/:id",
            ::handleProjectDelete);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugin-ide/projects/:id/download",
            ::handleProjectDownload);
}

// relay 本机插件管理 API：当前 relay 已安装插件的列表/界面/说明/调用/安装与生命周期动作。
// 与设备插件走同一套统一插件运行时（plugin/plugin_host.hpp），这里只是管理面入口。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/hash_util.hpp"
#include "plugins/plugin_repo.hpp"
#include "relay/plugin_host.hpp"
#include "plugin/plugin_host.hpp"
#include "plugin/plugin_json.hpp"

#include "common/logging.hpp"
#include "common/sha256.hpp"
#include "cpputil/json.hpp"

#include <cstdio>
#include <string>

using nlohmann::json;

namespace {

json itemJson(const rtplug::PluginInfo& i, bool with_versions = true) {
    return rtplug::infoJson(i, "relay", with_versions);
}

bool readFileAll(const std::string& path, std::string& out, std::string& err, size_t max = 32 * 1024 * 1024) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) {
        err = "文件不存在";
        return false;
    }
    char buf[65536];
    size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        out.append(buf, n);
        if (out.size() > max) {
            fclose(fp);
            err = "文件过大";
            return false;
        }
    }
    bool bad = ferror(fp) != 0;
    fclose(fp);
    if (bad) {
        err = "读取文件失败";
        return false;
    }
    return true;
}

std::string baseName(const std::string& p) {
    size_t k = p.find_last_of('/');
    return k == std::string::npos ? p : p.substr(k + 1);
}

void handleRelayPluginList(const AdminDeps& d, const HttpContextPtr& ctx) {
    (void)d;
    json items = json::array();
    for (auto& i : rtplug::list()) items.push_back(itemJson(i, true));
    apiJson(ctx, json{{"items", items}});
}

void handleRelayPluginSchema(const AdminDeps& d, const HttpContextPtr& ctx) {
    (void)d;
    std::string id = ctx->param("id");
    rtplug::PluginInfo info;
    if (!rtplug::get(id, info)) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    json ui = json::parse(info.ui_json, nullptr, false);
    if (ui.is_discarded() || !ui.is_object()) ui = json::object();
    apiJson(ctx, json{{"id", id}, {"schema_version", info.ui_schema}, {"schema", ui}});
}

void handleRelayPluginDoc(const AdminDeps& d, const HttpContextPtr& ctx) {
    (void)d;
    std::string id = ctx->param("id");
    rtplug::PluginInfo info;
    if (!rtplug::get(id, info)) {
        apiNotFound(ctx, "插件不存在");
        return;
    }
    apiJson(ctx, json{{"id", id}, {"version", info.active_version}, {"doc", rtplug::doc(id)}});
}

void handleRelayPluginCall(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string id = ctx->param("id");
    if (!rtplug::validId(id)) {
        apiBad(ctx, "插件 id 不合法");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string op = reqStr(req, "op");
    if (op.empty()) {
        apiBad(ctx, "缺少 op");
        return;
    }
    rtplug::OpInfo oi;
    if (!rtplug::opInfo(id, op, oi)) {
        apiBad(ctx, "插件未声明该操作: " + op);
        return;
    }
    if (oi.write && !hasPermIn(d, "plugin.write")) {
        apiError(ctx, HTTP_STATUS_FORBIDDEN, "该操作需要 plugin.write 权限");
        return;
    }
    json p = req.contains("params") && req["params"].is_object() ? req["params"] : json::object();
    bool timed_out = false;
    rtplug::CallResult r = rtplug::call(id, op, p.dump(), oi.timeout_ms, &timed_out);
    if (timed_out) {
        apiJson(ctx, json{{"ok", false}, {"error", "插件调用超时（" + op + "）"}});
        return;
    }
    if (oi.write) {
        writeAudit(d, currentActorSnapshot().username, "relay.plugin.call",
                   "relay/" + id + " " + op);
    }
    json out = json::parse(r.body, nullptr, false);
    if (!out.is_object()) {
        apiJson(ctx, json{{"ok", false}, {"error", "插件返回了非法 JSON"}});
        return;
    }
    apiJson(ctx, out);
}

void handleRelayPluginInstall(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string id = reqStr(req, "id");
    std::string version = reqStr(req, "version");
    std::string arch = reqStr(req, "arch");
    if (!pluginrepo::validId(id)) {
        apiBad(ctx, "插件 id 不合法");
        return;
    }
    if (d.cfg->file_dir.empty()) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "文件仓库没配置");
        return;
    }
    pluginrepo::Pkg pkg;
    std::string err;
    if (!pluginrepo::find(d.cfg->file_dir, "relay", id, version, arch, pkg, err)) {
        apiBad(ctx, err);
        return;
    }
    if (pkg.pkg_rel.empty()) {
        apiBad(ctx, "仓库里缺少该版本的 tar.gz 安装包");
        return;
    }
    {
        std::string st;
        d.db->pluginVersionState("relay", id, pkg.version, pkg.arch, st);
        if (!st.empty() && st != "published" && st != "deprecated") {
            apiBad(ctx, "插件版本未发布（当前状态: " + st + "）");
            return;
        }
    }
    std::string abs;
    if (!adminRepoPath(d.cfg->file_dir, pkg.pkg_rel, abs)) {
        apiBad(ctx, "仓库路径不合法");
        return;
    }
    std::string data;
    if (!readFileAll(abs, data, err)) {
        apiBad(ctx, err);
        return;
    }
    if (!pkg.pkg_sha256.empty() && rtutil::sha256Hex(data) != pkg.pkg_sha256) {
        apiBad(ctx, "插件包校验失败（sha256 不一致）");
        return;
    }
    std::string out_id, out_ver;
    bool ok = rtplug::install(baseName(pkg.pkg_rel), data, err, &out_id, &out_ver);
    if (!ok && out_id.empty()) {
        apiBad(ctx, err.empty() ? "安装失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "relay.plugin.install",
               "relay/" + out_id + " " + out_ver);
    json data_json = json{{"id", out_id}, {"version", out_ver}, {"active_version", out_ver}};
    if (!ok) {
        d.db->pluginRecordMetric("relay", out_id.empty() ? id : out_id, "install_fail");
        data_json["error"] = err;
        apiJson(ctx, json{{"ok", false}, {"error", err}, {"data", data_json}});
        return;
    }
    d.db->pluginRecordMetric("relay", out_id.empty() ? id : out_id, "install");
    apiJson(ctx, json{{"ok", true}, {"data", data_json}});
}

void handleRelayPluginAction(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string id = ctx->param("id");
    if (!rtplug::validId(id)) {
        apiBad(ctx, "插件 id 不合法");
        return;
    }
    json req = reqBodyObj(ctx);
    std::string action = reqStr(req, "action");
    std::string version = reqStr(req, "version");
    std::string err;
    bool ok = false;
    if (action == "load" || action == "enable") {
        ok = rtplug::enable(id, err);
    } else if (action == "unload" || action == "disable") {
        ok = rtplug::unload(id, err);
    } else if (action == "reload") {
        ok = rtplug::reload(id, err);
    } else if (action == "remove" || action == "delete") {
        ok = rtplug::remove(id, err);
    } else if (action == "delete_version") {
        if (version.empty()) {
            apiBad(ctx, "delete_version 需要指定版本");
            return;
        }
        ok = rtplug::removeVersion(id, version, err);
    } else if (action == "activate" || action == "rollback") {
        ok = rtplug::activate(id, version, err);
    } else {
        apiBad(ctx, "不支持的动作: " + action);
        return;
    }
    if (!ok) {
        apiBad(ctx, err.empty() ? "操作失败" : err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "relay.plugin.action",
               "relay/" + id + " " + action + (version.empty() ? "" : " " + version));
    rtplug::PluginInfo info;
    if (rtplug::get(id, info)) {
        apiJson(ctx, json{{"ok", true}, {"data", itemJson(info, true)}});
        return;
    }
    apiJson(ctx, json{{"ok", true}, {"data", json{{"id", id}, {"removed", true}}}});
}

// 调用接口是 POST，但读 op 不写审计：写 op 在 handler 里校验 plugin.write 并写审计。
// 不走 onRoute 的 auditRequire，避免读 op 触发「写接口没有写审计」告警。
void registerRelayPluginCallRoute(const AdminDeps& d) {
    if (d.service == nullptr) return;
    AdminDeps deps = d;
    d.service->Handle("POST", "/api/v1/relay-plugins/:id/call", [deps](const HttpContextPtr& ctx) {
        std::string role;
        int rc = checkPerm(deps, ctx, "plugin.read", role);
        if (rc) return rc;
        try {
            handleRelayPluginCall(deps, ctx);
            return (int)ctx->response->status_code;
        } catch (const std::exception& e) {
            logf_e_("[admin] /api/v1/relay-plugins/:id/call 抛异常: %s", e.what());
        } catch (...) {
            logf_e_("[admin] /api/v1/relay-plugins/:id/call 抛未知异常");
        }
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "internal error");
        return (int)ctx->response->status_code;
    });
}

} // namespace

void AdminServer::registerRelayPluginRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.read", "GET", "/api/v1/relay-plugins", ::handleRelayPluginList);
    onRoute(d, "plugin.read", "GET", "/api/v1/relay-plugins/:id/schema", ::handleRelayPluginSchema);
    onRoute(d, "plugin.read", "GET", "/api/v1/relay-plugins/:id/doc", ::handleRelayPluginDoc);
    registerRelayPluginCallRoute(d);
    onRoute(d, "plugin.write", "POST", "/api/v1/relay-plugins/install", ::handleRelayPluginInstall);
    onRoute(d, "plugin.write", "POST", "/api/v1/relay-plugins/:id/action", ::handleRelayPluginAction);
}
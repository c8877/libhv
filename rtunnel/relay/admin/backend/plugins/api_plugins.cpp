// 插件平台 API：包仓库（列表/详情/文档/下载/删除/入库）与批量部署。
//
// 仓库按 plugins/<kind>/<id>/<version>/<arch>/ 存放（kind=agent/relay/client），设备侧安装由调度器逐设备推送
// （见 plugin_scheduler.cpp）。这里只做校验、落库和审计。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/hash_util.hpp"
#include "device/proxy_util.hpp"
#include "plugins/plugin_repo.hpp"
#include "plugins/plugin_signer.hpp"

#include "common/logging.hpp"
#include "common/fs_util.hpp"
#include "cpputil/json.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

#include <sys/stat.h>
#include <sys/types.h>

using nlohmann::json;

namespace {

json versionJson(const pluginrepo::Pkg& p) {
    json v;
    v["version"] = p.version;
    v["arch"] = p.arch;
    v["size"] = p.size;
    v["sha256"] = p.sha256;
    v["mtime_ms"] = p.mtime_ms;
    v["kind"] = p.kind;
    v["doc"] = !p.doc_rel.empty();
    v["download"] = "/api/v1/plugins/" + p.kind + "/" + p.id + "/download?version=" + p.version + "&arch=" + p.arch;
    if (!p.changelog.empty()) v["changelog"] = p.changelog;
    return v;
}

bool readFileAll(const std::string& path, std::string& out, std::string& err, size_t max = 8 * 1024 * 1024) {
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
    fclose(fp);
    return true;
}


// 插件包上传：先落到 plugins/_incoming/<id>/，再由 /plugins/commit 收进版本目录。
// 复用文件仓库的分片协议（?append=1&upload=..&offset=..、?finalize=1），但只允许写
// 这个固定前缀，避免 plugin.write 变成任意文件写入。
bool validPluginIncomingDir(const std::string& dir) {
    if (dir.size() > 64 || dir.find("..") != std::string::npos || !adminValidRepoPath(dir)) return false;
    const std::string prefix = "plugins/_incoming/";
    if (dir.compare(0, prefix.size(), prefix) != 0) return false;
    std::string rest = dir.substr(prefix.size());
    size_t slash = rest.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= rest.size()) return false;
    std::string kind = rest.substr(0, slash);
    std::string sub = rest.substr(slash + 1);
    if (!pluginrepo::validKind(kind)) return false;
    if (sub.find('/') != std::string::npos) return false;
    return true;
}

void handlePluginUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    std::string dir = urlDecode(ctx->param("dir"));
    if (!validPluginIncomingDir(dir)) {
        apiBad(ctx, "上传目录不合法（应为 plugins/_incoming/<agent|relay|client>/<随机目录>）");
        return;
    }
    std::string abs;
    if (d.cfg->file_dir.empty() || !adminRepoPath(d.cfg->file_dir, dir, abs) || !rtfs::mkdirs(abs, 0700)) {
        apiBad(ctx, "无法创建上传目录");
        return;
    }
    adminFileUpload(d, ctx, role, dir);
}

int handlePluginUploadStatus(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string dir = urlDecode(ctx->param("dir"));
    if (!validPluginIncomingDir(dir)) {
        apiBad(ctx, "上传目录不合法（应为 plugins/_incoming/<agent|relay|client>/<随机目录>）");
        return (int)ctx->response->status_code;
    }
    return adminUploadStatus(d, ctx);
}

} // namespace

void handlePluginRepoList(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    if (!kind.empty() && !pluginrepo::validKind(kind)) {
        apiBad(ctx, "kind 只能是 agent/relay/client");
        return;
    }
    std::vector<pluginrepo::Pkg> all;
    std::string err;
    if (!pluginrepo::list(d.cfg->file_dir, all, err, kind)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err);
        return;
    }
    // 按 kind + id 聚合，版本号倒序
    json items = json::array();
    json cur;
    std::string cur_key;
    auto flush = [&]() {
        if (!cur_key.empty()) items.push_back(cur);
        cur = json::object();
    };
    for (auto& p : all) {
        std::string key = p.kind + "/" + p.id;
        if (key != cur_key) {
            flush();
            cur_key = key;
            cur["kind"] = p.kind;
            cur["id"] = p.id;
            cur["name"] = p.name;
            cur["description"] = p.description;
            cur["versions"] = json::array();
        }
        cur["versions"].push_back(versionJson(p));
    }
    flush();
    apiJson(ctx, json{{"items", items}});
}

void handlePluginRepoGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    json out;
    std::string err;
    if (!pluginrepo::get(d.cfg->file_dir, kind, id, out, err)) {
        apiNotFound(ctx, err);
        return;
    }
    apiJson(ctx, out);
}

void handlePluginRepoDoc(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    std::string arch = ctx->param("arch");
    std::string err;
    std::string doc = pluginrepo::readDoc(d.cfg->file_dir, kind, id, version, arch, err);
    if (!err.empty() && doc.empty()) {
        apiNotFound(ctx, err);
        return;
    }
    ctx->response->content_type = TEXT_MARKDOWN;
    ctx->send(doc);
}

void handlePluginRepoDownload(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    std::string arch = ctx->param("arch");
    pluginrepo::Pkg p;
    std::string err;
    if (!pluginrepo::find(d.cfg->file_dir, kind, id, version, arch, p, err)) {
        apiNotFound(ctx, err);
        return;
    }
    bool want_pkg = ctx->param("pkg") == "1";
    std::string rel = want_pkg ? p.pkg_rel : p.so_rel;
    if (want_pkg && rel.empty()) {
        apiNotFound(ctx, "仓库里缺少该版本的 tar.gz 安装包");
        return;
    }
    std::string abs;
    if (!adminRepoPath(d.cfg->file_dir, rel, abs)) {
        apiBad(ctx, "仓库路径不合法");
        return;
    }
    std::string body;
    if (!readFileAll(abs, body, err, 32 * 1024 * 1024)) {
        apiNotFound(ctx, err);
        return;
    }
    ctx->response->content_type = want_pkg ? APPLICATION_GZIP : APPLICATION_OCTET_STREAM;
    ctx->response->headers["Content-Disposition"] =
        "attachment; filename=\"" +
        (want_pkg ? id + "-" + p.version + "-" + p.arch + ".tar.gz" : "lib" + id + ".so") + "\"";
    if (want_pkg && !p.pkg_sha256.empty()) ctx->response->headers["X-Package-Sha256"] = p.pkg_sha256;
    ctx->send(body);
}

void handlePluginRepoDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string kind = ctx->param("kind");
    std::string id = ctx->param("id");
    std::string version = ctx->param("version");
    std::string arch = ctx->param("arch");
    std::string err;
    if (!pluginrepo::remove(d.cfg->file_dir, kind, id, version, arch, err)) {
        apiBad(ctx, err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.write",
               "delete repo " + kind + "/" + id + " " + version + " " + arch);
    apiJson(ctx, json{{"ok", true}});
}

// 上传落到 plugins/_incoming/<dir>，这里再收进仓库布局。
void handlePluginCommit(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string kind = reqStr(req, "kind");
    if (kind.empty()) kind = "agent";
    if (!pluginrepo::validKind(kind)) {
        apiBad(ctx, "kind 只能是 agent/relay/client");
        return;
    }
    std::string id = reqStr(req, "id");
    std::string version = reqStr(req, "version");
    std::string arch = reqStr(req, "arch");
    std::string dir = reqStr(req, "dir");
    std::string name = reqStr(req, "name");
    std::string label = reqStr(req, "label");
    std::string description = reqStr(req, "description");
    std::string changelog = reqStr(req, "changelog");
    std::string doc = reqStr(req, "doc");
    if (dir.empty() || dir.find("..") != std::string::npos) {
        apiBad(ctx, "上传目录不合法");
        return;
    }
    if (name.empty() || name.find('/') != std::string::npos) {
        apiBad(ctx, "文件名不合法");
        return;
    }
    pluginrepo::Pkg p;
    std::string err;
    if (!pluginrepo::commit(d.cfg->file_dir, kind, id, version, arch, dir, name, label, description,
                            changelog, doc, p, err)) {
        apiBad(ctx, err);
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.write",
               "upload " + kind + "/" + id + " " + version + " " + arch + " " +
                   std::to_string(p.size));
    apiJson(ctx, json{{"ok", true}, {"data", versionJson(p)}});
}

void handlePluginDeploy(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req = reqBodyObj(ctx);
    std::string action = reqStr(req, "action");
    std::string kind = reqStr(req, "kind");
    if (kind.empty()) kind = "agent";
    if (kind != "agent") {
        apiBad(ctx, "只有 agent 插件支持设备批量部署；relay/client 请走本机插件入口");
        return;
    }
    std::string id = reqStr(req, "id");
    std::string version = reqStr(req, "version");
    std::string arch = reqStr(req, "arch");
    static const char* kActions[] = {"install", "load", "enable", "unload", "uninstall",
                                     "reload", "delete", "delete_version", "rollback", "activate"};
    bool ok_action = false;
    for (auto* a : kActions)
        if (action == a) ok_action = true;
    if (!ok_action) {
        apiBad(ctx, "不支持的动作");
        return;
    }
    if (!pluginrepo::validId(id)) {
        apiBad(ctx, "插件 id 不合法");
        return;
    }
    if (d.cfg->file_dir.empty()) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "文件仓库没配置");
        return;
    }

    json devs = req.contains("devids") && req["devids"].is_array() ? req["devids"] : json::array();
    if (devs.empty()) {
        apiBad(ctx, "devids 不能为空");
        return;
    }
    if (devs.size() > 64) {
        apiBad(ctx, "一次最多 64 台设备");
        return;
    }

    pluginrepo::Pkg pkg;
    std::string err;
    bool with_file = (action == "install");
    if (with_file) {
        if (!pluginrepo::find(d.cfg->file_dir, "agent", id, version, arch, pkg, err)) {
            apiBad(ctx, err);
            return;
        }
        version = pkg.version;
        arch = pkg.arch;
    } else if (version.empty() && (action == "delete_version" || action == "activate")) {
        // rollback 不带版本时回滚到上一版，由设备自己决定
        apiBad(ctx, "该动作需要指定版本");
        return;
    }

    std::string batch = AdminDb::randomHex(4);
    long long deadline = AdminDb::nowMs() + 180 * 1000;
    int created = 0;
    json skipped = json::array();
    for (auto& dv : devs) {
        if (!dv.is_string()) continue;
        std::string devid = dv.get<std::string>();
        if (!ownsDevidIn(d, devid)) {
            skipped.push_back(json{{"devid", devid}, {"error", "forbidden"}});
            continue;
        }
        long long tid = 0;
        // 安装走 tar.gz（manifest 决定版本），其它动作不需要文件
        if (with_file && pkg.pkg_rel.empty()) {
            skipped.push_back(json{{"devid", devid}, {"error", "仓库里缺少该版本的 tar.gz 安装包"}});
            continue;
        }
        std::string file = with_file ? pkg.pkg_rel : std::string();
        long long fsize = with_file ? pkg.pkg_size : 0;
        std::string fsha = with_file ? pkg.pkg_sha256 : std::string();
        // 暂存目录按插件/版本分开：plugins/stage/<id>/<version>/<包名>，
        // 不再把不同插件、不同版本的包全堆在 plugins/stage 根目录。
        std::string stage_sub = "plugins/stage/" + id + "/" + version;
        if (!d.db->pluginInsert(batch, devid, id, version, arch, action, file, fsize,
                                fsha, stage_sub, "", deadline, &tid)) {
            skipped.push_back(json{{"devid", devid}, {"error", "任务写入失败"}});
            continue;
        }
        created++;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.write",
               "deploy " + action + " agent/" + id + " " + version + " batch=" + batch +
                   " devices=" + std::to_string(created));
    ctx->send(json{{"ok", true},
                   {"data", json{{"batch_id", batch}, {"created", created}, {"skipped", skipped}}}}
                  .dump());
}

void handlePluginJobs(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string batch = ctx->param("batch");
    std::string out;
    if (!d.db->pluginJobs(batch, std::vector<std::string>(), out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "查询失败");
        return;
    }
    // 受限账号只看自己的设备：行数上限 200，逐行判断足够快
    if (devScopeRestricted()) {
        json j = json::parse(out, nullptr, false);
        if (j.is_object()) {
            json items = json::array();
            json summary = json::object();
            for (auto& it : j.value("items", json::array())) {
                std::string dev = it.value("devid", std::string());
                if (!ownsDevidIn(d, dev)) continue;
                std::string st = it.value("status", std::string());
                summary[st] = summary.value(st, 0) + 1;
                items.push_back(it);
            }
            out = json{{"items", items}, {"summary", summary}}.dump();
        }
    }
    ctx->send(out);
}

void handlePluginJobCancel(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        apiBad(ctx, "bad id");
        return;
    }
    if (!d.db->taskSetCanceled(id, "canceled by user")) {
        apiBad(ctx, "取消失败（任务可能已结束）");
        return;
    }
    writeAudit(d, currentActorSnapshot().username, "plugin.write",
               "cancel job " + std::to_string(id));
    apiJson(ctx, json{{"ok", true}});
}

// GET /api/v1/plugins/signing-key —— relay 的插件签名公钥（PEM），排障与设备手动登记用
void handlePluginSigningKey(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string pub, err;
    if (!pluginsign::publicKey(*d.cfg, pub, err)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, err.empty() ? "读取签名公钥失败" : err);
        return;
    }
    apiJson(ctx, json{{"public_key", pub}});
}

// ---- 路由注册（与 handler 同一文件）----
void AdminServer::registerPluginRoutes() {
    AdminDeps d = deps();
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins", ::handlePluginRepoList);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/jobs", ::handlePluginJobs);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/signing-key", ::handlePluginSigningKey);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/:kind/:id", ::handlePluginRepoGet);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/:kind/:id/doc", ::handlePluginRepoDoc);
    onRoute(d, "plugin.read", "GET", "/api/v1/plugins/:kind/:id/download",
            ::handlePluginRepoDownload);
    onRoute(d, "plugin.write", "POST", "/api/v1/plugins/commit", ::handlePluginCommit);
    onRoleRoute(d, "plugin.write", "POST", "/api/v1/plugins/upload/:name", ::handlePluginUpload);
    onRouteAsync(d, "plugin.write", "GET", "/api/v1/plugins/upload-status/:name",
                 ::handlePluginUploadStatus);
    onRoute(d, "plugin.write", "DELETE", "/api/v1/plugins/:kind/:id", ::handlePluginRepoDelete);
    onRoute(d, "plugin.write", "POST", "/api/v1/plugins/deploy", ::handlePluginDeploy);
    onRoute(d, "plugin.write", "POST", "/api/v1/plugins/jobs/:id/cancel", ::handlePluginJobCancel);
}

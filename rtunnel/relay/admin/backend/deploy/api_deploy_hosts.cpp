// 运维 → 部署：主机列表/增删改、连通性探测、网段扫描、安装包列表与上传。
#include "core/admin_server.hpp"
#include "core/hash_util.hpp"
#include "deploy/deploy_internal.hpp"
#include "device/proxy_util.hpp"
#include "../../../common/net_scan.hpp"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <unistd.h>

#include <cstring>
#include <ctime>
#include <string>
#include <vector>

using nlohmann::json;

void handleDeployHosts(const AdminDeps& d, const HttpContextPtr& ctx) {
    std::string out;
    if (!d.db->deployHostList(out)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"db error\"}");
        return;
    }
    ctx->send(out);
}

void handleDeployHostCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
    std::string name = hv::trim(req.value("name", std::string()));
    std::string host = hv::trim(req.value("host", std::string()));
    std::string user = hv::trim(req.value("username", std::string()));
    std::string auth = req.value("auth", std::string("password"));
    std::string note = req.value("note", std::string());
    int port = req.value("port", 22);
    bool sudo = req.value("sudo", false);
    if (name.empty()) name = host;
    if (!dSafeHost(host)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"主机地址不合法\"}");
        return;
    }
    if (!dSafeToken(user)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"用户名不合法\"}");
        return;
    }
    std::string secret = req.value("secret", std::string());
    if (secret.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"需要提供密码或私钥\"}");
        return;
    }
    std::string err;
    long long id = 0;
    if (!d.db->deployHostSave(0, name, host, port, user, auth, sudo, note, id, err)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":" + json(err).dump() + "}");
        return;
    }
    std::string base = dBaseDir(d.cfg->db_path);
    dEnsureDir(base);
    std::string path = base + "/" + std::to_string(id) + (auth == "key" ? ".key" : ".secret");
    if (!dWriteFile(path, auth == "key" ? secret : secret + "\n", 0600)) {
        d.db->deployHostDelete(id);
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"凭据保存失败\"}");
        return;
    }
    chmod(path.c_str(), 0600);
    d.db->deployHostSetSecret(id, true);
    writeAuditEx(d, "deploy.host.add", "deploy_host", std::to_string(id), "ok",
            host + ":" + std::to_string(port) + " " + user);
    json out;
    out["id"] = id;
    ctx->send(out.dump());
}

void handleDeployHostUpdate(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string cur;
    if (id <= 0 || !d.db->deployHostGet(id, cur)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"host not found\"}");
        return;
    }
    auto old = json::parse(cur, nullptr, false);
    auto req = json::parse(ctx->body(), nullptr, false);
    if (old.is_discarded() || req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
    std::string name = hv::trim(req.value("name", old.value("name", std::string())));
    std::string host = hv::trim(req.value("host", old.value("host", std::string())));
    std::string user = hv::trim(req.value("username", old.value("username", std::string())));
    std::string auth = req.value("auth", old.value("auth", std::string("password")));
    std::string note = req.value("note", old.value("note", std::string()));
    int port = req.value("port", old.value("port", 22));
    bool sudo = req.value("sudo", old.value("sudo", false));
    if (name.empty()) name = host;
    if (!dSafeHost(host) || !dSafeToken(user)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"主机地址或用户名不合法\"}");
        return;
    }
    std::string err;
    if (!d.db->deployHostSave(id, name, host, port, user, auth, sudo, note, id, err)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":" + json(err).dump() + "}");
        return;
    }
    // 换认证方式要把旧凭据删掉，避免钥匙串里留一份
    std::string base = dBaseDir(d.cfg->db_path);
    if (auth != old.value("auth", std::string("password"))) {
        unlink((base + "/" + std::to_string(id) + ".secret").c_str());
        unlink((base + "/" + std::to_string(id) + ".key").c_str());
        d.db->deployHostSetSecret(id, false);
    }
    std::string secret = req.value("secret", std::string());
    if (!secret.empty()) {
        dEnsureDir(base);
        std::string path = base + "/" + std::to_string(id) + (auth == "key" ? ".key" : ".secret");
        if (!dWriteFile(path, auth == "key" ? secret : secret + "\n", 0600)) {
            ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
            ctx->send("{\"error\":\"凭据保存失败\"}");
            return;
        }
        chmod(path.c_str(), 0600);
        d.db->deployHostSetSecret(id, true);
    }
    writeAuditEx(d, "deploy.host.update", "deploy_host", std::to_string(id), "ok", host + ":" + std::to_string(port));
    ctx->send("{\"ok\":true}");
}

void handleDeployHostDelete(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    if (id <= 0) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad id\"}");
        return;
    }
    if (d.db->deployJobRunningForHost(id)) {
        ctx->response->status_code = HTTP_STATUS_CONFLICT;
        ctx->send("{\"error\":\"这台主机还有正在执行的部署作业\"}");
        return;
    }
    std::string base = dBaseDir(d.cfg->db_path);
    unlink((base + "/" + std::to_string(id) + ".secret").c_str());
    unlink((base + "/" + std::to_string(id) + ".key").c_str());
    d.db->deployHostDelete(id);
    writeAuditEx(d, "deploy.host.delete", "deploy_host", std::to_string(id), "ok", "");
    ctx->send("{\"ok\":true}");
}

// 连接测试 + 环境探测：返回架构、是否 root、是否 systemd、/tmp 剩余、已装版本
void handleDeployProbe(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string cur;
    if (id <= 0 || !d.db->deployHostGet(id, cur)) {
        ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
        ctx->send("{\"error\":\"host not found\"}");
        return;
    }
    auto hj = json::parse(cur, nullptr, false);
    if (hj.is_discarded()) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"bad host row\"}");
        return;
    }
    DeployHostCtx h;
    dFillHost(d.cfg->db_path, hj, h);
    if (h.secret.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"这台主机还没有保存凭据\"}");
        return;
    }
    std::string cmd =
        "echo \"ARCH=$(uname -m)\"; echo \"UID=$(id -u)\"; "
        "echo \"HOSTNAME=$(hostname 2>/dev/null)\"; "
        "if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then "
        "echo SYSTEMD=1; else echo SYSTEMD=0; fi; "
        "echo \"FREE_KB=$(df -Pk /tmp 2>/dev/null | awk 'NR==2{print $4}')\"; "
        "if [ -x /opt/rtunnel/agent/install.sh ]; then "
        "/opt/rtunnel/agent/install.sh --status 2>/dev/null | sed 's/^/AGENT_/'; "
        "elif [ -x /opt/rtunnel/relay/install.sh ]; then "
        "/opt/rtunnel/relay/install.sh --status 2>/dev/null | sed 's/^/RELAY_/'; "
        "else echo INSTALLED=none; fi";
    DeployConn pc;
    pc.h = h;
    pc.deps = proxyDepsOf(d);
    pc.has_deps = true;
    {
        auto bj = json::parse(ctx->body(), nullptr, false);
        if (bj.is_object()) pc.via_devid = bj.value("via_devid", std::string());
    }
    auto r = dRemote(pc, cmd, 25, 0);
    if (!r.ok) {
        d.db->deployHostMark(id, "unreachable");
        json out;
        out["ok"] = false;
        out["error"] = r.err + (r.out.empty() ? std::string() : ("：" + hv::trim(r.out)));
        ctx->response->status_code = HTTP_STATUS_BAD_GATEWAY;
        ctx->send(out.dump());
        return;
    }
    json out;
    out["ok"] = true;
    out["raw"] = r.out;
    auto grab = [&](const char* key) -> std::string {
        std::string k = std::string(key) + "=";
        size_t p = r.out.find(k);
        if (p == std::string::npos) return std::string();
        p += k.size();
        size_t e = r.out.find('\n', p);
        std::string v = r.out.substr(p, (e == std::string::npos ? r.out.size() : e) - p);
        if (!v.empty() && v.back() == '\r') v.pop_back();
        return hv::trim(v);
    };
    out["arch"] = grab("ARCH");
    out["uid"] = atoi(grab("UID").c_str());
    out["hostname"] = grab("HOSTNAME");
    out["systemd"] = grab("SYSTEMD") == "1";
    out["free_kb"] = atoll(grab("FREE_KB").c_str());
    out["installed"] = grab("INSTALLED");
    out["agent_status"] = grab("AGENT_current");
    out["relay_status"] = grab("RELAY_current");
    d.db->deployHostMark(id, "ok");
    writeAuditEx(d, "deploy.probe", "deploy_host", std::to_string(id), "ok",
            "arch=" + out.value("arch", std::string()));
    ctx->send(out.dump());
}

// 扫描网段里开着 SSH 的主机：nmap 优先，没有 nmap 的镜像退回内置 TCP 扫描
void handleDeployScan(const AdminDeps& d, const HttpContextPtr& ctx) {
    auto req = json::parse(ctx->body(), nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"bad json\"}");
        return;
    }
    std::string cidr = hv::trim(req.value("cidr", std::string()));
    int port = req.value("port", 22);
    int timeout_ms = req.value("timeout_ms", 800);
    std::string engine = req.value("engine", std::string("auto"));
    if (engine != "nmap" && engine != "tcp") engine = "auto";
    if (port < 1 || port > 65535) port = 22;
    auto r = netScanSubnet(cidr, port, timeout_ms, engine);
    if (!r.ok) {
        json out;
        out["error"] = r.error;
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send(out.dump());
        return;
    }
    // 已经登记过的主机标出来，页面上就不用重复添加
    std::map<std::string, long long> known;
    std::string hosts_raw;
    if (d.db->deployHostList(hosts_raw)) {
        auto hj = json::parse(hosts_raw, nullptr, false);
        if (hj.is_object() && hj.contains("items")) {
            for (auto& h : hj["items"]) {
                known[h.value("host", std::string()) + ":" +
                      std::to_string(h.value("port", 22))] = h.value("id", (long long)0);
            }
        }
    }
    json items = json::array();
    for (auto& h : r.items) {
        json o;
        o["host"] = h.host;
        o["port"] = h.port;
        o["service"] = h.service;
        auto it = known.find(h.host + ":" + std::to_string(h.port));
        o["known"] = (it != known.end());
        if (it != known.end()) o["host_id"] = it->second;
        items.push_back(o);
    }
    json out;
    out["engine"] = r.engine;
    out["cidr"] = cidr;
    out["port"] = port;
    out["scanned"] = r.scanned;
    out["duration_ms"] = r.duration_ms;
    out["items"] = items;
    writeAuditEx(d, "deploy.scan", "deploy_host", cidr, "ok",
            "engine=" + r.engine + " found=" + std::to_string(items.size()));
    ctx->send(out.dump());
}

void handleDeployPackages(const AdminDeps& d, const HttpContextPtr& ctx) {
    json out;
    json items = json::array();
    std::vector<PkgInfo> pkgs;
    if (d.cfg->file_dir.empty() || !dListPackages(d.cfg->file_dir, pkgs)) {
        out["items"] = items;
        out["hint"] = "文件仓库没配置，或 packages/ 下还没有安装包";
        ctx->send(out.dump());
        return;
    }
    for (auto& p : pkgs) {
        json j;
        j["name"] = p.name;
        j["path"] = p.path;
        j["component"] = p.component;
        j["version"] = p.version;
        j["arch"] = p.arch;
        j["variant"] = p.variant;
        j["size"] = p.size;
        j["mtime_ms"] = p.mtime_ms;
        items.push_back(j);
    }
    out["items"] = items;
    ctx->send(out.dump());
}


void handleDeployPackageUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role) {
    std::string name = urlDecode(ctx->param("name"));
    PkgInfo p;
    if (!dParsePkg(name, p)) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"文件名要按 rtunnel-<组件>[-<变体>]-<版本>-<架构>.tar.gz\"}");
        return;
    }
    if (d.cfg->file_dir.empty()) {
        ctx->response->status_code = HTTP_STATUS_BAD_REQUEST;
        ctx->send("{\"error\":\"没有配置文件仓库（--admin-file-dir）\"}");
        return;
    }
    std::string dir = "packages/" + p.component + "/" + p.version + "/" + p.arch;
    std::string abs;
    if (!adminRepoPath(d.cfg->file_dir, dir, abs) || !dMkdirP(abs)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":\"建仓库目录失败\"}");
        return;
    }
    adminFileUpload(d, ctx, role, dir);
}


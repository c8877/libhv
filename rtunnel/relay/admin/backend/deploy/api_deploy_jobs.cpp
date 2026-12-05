// 运维 → 部署：作业创建/查询/取消，以及真正的执行流程（SSH 上传 + install.sh）。
//
// 执行部分是整个部署里最长的一段：准备环境、传包、跑安装、健康检查、清理，
// 因此在 jobs 这边集中，hosts 侧只做登记与探测。
#include "core/admin_server.hpp"
#include "core/api_reply.hpp"
#include "core/hash_util.hpp"
#include "deploy/deploy_internal.hpp"
#include "device/proxy_util.hpp"
#include "../../../common/net_scan.hpp"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include <unistd.h>

#include <chrono>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;

void handleDeployJobCreate(const AdminDeps& d, const HttpContextPtr& ctx) {
    json req;
    if (!reqObj(ctx, req)) return;
    long long host_id = req.value("host_id", (long long)0);
    std::string cur;
    if (host_id <= 0 || !d.db->deployHostGet(host_id, cur)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "host not found");
        return;
    }
    auto hj = json::parse(cur, nullptr, false);
    std::string component = req.value("component", std::string());
    if (component != "agent" && component != "relay" && component != "client") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "component 只能是 agent/relay/client");
        return;
    }
    // 安装包只从文件仓库取：package 传列表里的 path（也接受文件名，按仓库解析）
    std::string pkg_arg = hv::trim(req.value("package", std::string()));
    PkgInfo pi;
    bool found = false;
    std::vector<PkgInfo> pkgs;
    if (!pkg_arg.empty() && !d.cfg->file_dir.empty() && dListPackages(d.cfg->file_dir, pkgs)) {
        for (auto& p : pkgs) {
            if (p.path == pkg_arg || (pkg_arg.find('/') == std::string::npos && p.name == pkg_arg)) {
                pi = p;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "文件仓库里没有这个安装包（packages/<组件>/<版本>/<架构>/）");
        return;
    }
    if (pi.component != component) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "安装包是 " + pi.component + "，和选的组件 " + component + " 不匹配");
        return;
    }
    std::string pkg = pi.name;
    std::string path;
    struct stat st{};
    if (!adminRepoPath(d.cfg->file_dir, pi.path, path) || stat(path.c_str(), &st) != 0 ||
        !S_ISREG(st.st_mode) || st.st_size <= 0) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "安装包文件读不到，可能在扫描后又被删掉了");
        return;
    }
    std::string variant = req.value("variant", pi.variant);
    if (component == "agent" && variant != "lite" && variant != "web") {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "agent 变体只能是 lite 或 web");
        return;
    }
    std::string prefix = hv::trim(req.value("prefix", std::string()));
    if (prefix.empty()) {
        prefix = component == "agent" ? "/opt/rtunnel/agent"
                 : component == "relay" ? "/opt/rtunnel/relay"
                                        : "/opt/rtunnel/client";
    }
    if (!dSafeAbsPath(prefix)) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "安装目录必须是绝对路径且不含 ..");
        return;
    }
    json options = req.value("options", json::object());
    if (!options.is_object()) options = json::object();
    if (req.contains("no_units") && !req["no_units"].is_boolean()) {
        apiError(ctx, HTTP_STATUS_BAD_REQUEST, "no_units 必须是布尔值");
        return;
    }
    bool no_units = req.value("no_units", false);
    options["no_units"] = no_units;
    options["pkg_path"] = pi.path;
    // 组件参数校验（这些值会被拼进远端命令，先卡死字符集）
    if (component == "agent") {
        std::string devid = options.value("devid", std::string());
        // devid 允许留空或 auto：真正部署时按目标机 MAC 现算
        if (!devid.empty() && devid != "auto" && !dSafeToken(devid)) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "设备 ID 只能是字母数字和 . _ -");
            return;
        }
        std::string server = options.value("server", std::string());
        if (!dSafeHost(server) || server.find(':') == std::string::npos) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "relay 地址要写成 host:port");
            return;
        }
        if (!dSafePorts(options.value("allow", std::string()))) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "端口白名单格式不对（如 22,8080）");
            return;
        }
    }
    if (component == "client" || component == "relay") {
        std::string server = options.value("server", std::string());
        if (!server.empty() && (!dSafeHost(server) || server.find(':') == std::string::npos)) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "relay 地址要写成 host:port");
            return;
        }
        int admin_port = options.value("admin_port", 9443);
        if (admin_port < 1 || admin_port > 65535) {
            apiError(ctx, HTTP_STATUS_BAD_REQUEST, "管理端口不合法");
            return;
        }
    }
    if (d.db->deployJobRunningForHost(host_id)) {
        apiError(ctx, HTTP_STATUS_CONFLICT, "这台主机已有排队中或执行中的部署，等它结束再试");
        return;
    }
    std::string actor = currentActorLabel();
    // 设备令牌要挂在账号下：作业线程里没有请求身份，创建时先记下来
    options["actor_user_id"] = currentActorId();
    long long job_id = 0;
    std::string err;
    if (!d.db->deployJobCreate(host_id, hj.value("host", std::string()), hj.value("username", std::string()),
                             component, pi.version, pi.arch, variant, pkg, prefix,
                             options.dump(), actor, job_id, err)) {
        ctx->response->status_code = HTTP_STATUS_INTERNAL_SERVER_ERROR;
        ctx->send("{\"error\":" + json(err).dump() + "}");
        return;
    }
    writeAuditEx(d, "deploy.job.create", "deploy_job", std::to_string(job_id), "ok",
            component + " -> " + hj.value("host", std::string()) + " " + pi.version);
    dCancelClear(job_id);
    d.spawn([d, job_id]() { deployRunJob(d, job_id); });
    json out;
    out["id"] = job_id;
    ctx->send(out.dump());
}

void handleDeployJobs(const AdminDeps& d, const HttpContextPtr& ctx) {
    int limit = atoi(ctx->param("limit").c_str());
    std::string out;
    if (!d.db->deployJobList(limit, out)) {
        apiError(ctx, HTTP_STATUS_INTERNAL_SERVER_ERROR, "db error");
        return;
    }
    ctx->send(out);
}

void handleDeployJobGet(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string out;
    if (id <= 0 || !d.db->deployJobGet(id, out)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "job not found");
        return;
    }
    ctx->send(out);
}

void handleDeployJobCancel(const AdminDeps& d, const HttpContextPtr& ctx) {
    long long id = atoll(ctx->param("id").c_str());
    std::string out;
    if (id <= 0 || !d.db->deployJobGet(id, out)) {
        apiError(ctx, HTTP_STATUS_NOT_FOUND, "job not found");
        return;
    }
    auto j = json::parse(out, nullptr, false);
    std::string status = j.value("status", std::string());
    if (status != "queued" && status != "running") {
        apiError(ctx, HTTP_STATUS_CONFLICT, "作业已经结束");
        return;
    }
    // 只置标志：执行线程在每个读循环里检查，随后断开通道
    dCancelAdd(id);
    writeAuditEx(d, "deploy.job.cancel", "deploy_job", std::to_string(id), "ok", "");
    ctx->send("{\"ok\":true}");
}


void deployRunJob(const AdminDeps& d, long long job_id) {
    std::string job_json;
    if (!d.db->deployJobGet(job_id, job_json)) return;
    auto job = json::parse(job_json, nullptr, false);
    if (job.is_discarded()) return;
    long long host_id = job.value("host_id", (long long)0);
    std::string component = job.value("component", std::string());
    std::string pkg = job.value("pkg", std::string());
    std::string prefix = job.value("prefix", std::string());
    std::string variant = job.value("variant", std::string());
    json options = json::parse(job.value("options", std::string("{}")), nullptr, false);
    if (!options.is_object()) options = json::object();
    bool no_units = options.value("no_units", false);

    std::string host_json;
    if (!d.db->deployHostGet(host_id, host_json)) {
        dLog(*d.db, job_id, "准备", "主机记录不存在", "failed", "host not found");
        return;
    }
    auto hj = json::parse(host_json, nullptr, false);
    DeployHostCtx h;
    dFillHost(d.cfg->db_path, hj, h);
    DeployConn conn;
    conn.h = h;
    conn.deps = proxyDepsOf(d);
    conn.has_deps = true;
    conn.via_devid = options.value("via_devid", std::string());

    std::string actor = job.value("actor", std::string("system"));
    auto fail = [&](const std::string& step, const std::string& msg) {
        dCancelClear(job_id);
        dLog(*d.db, job_id, step, "失败：" + msg, "failed", msg);
        json ev;
        ev["id"] = job_id;
        ev["component"] = component;
        ev["host"] = h.host;
        ev["status"] = "failed";
        ev["error"] = msg;
        emitEventTo(d, "deploy", ev.dump());
        writeAuditAs(d, actor, "deploy.job.failed", std::to_string(job_id) + " " + component + " " + msg);
    };
    auto cancel = [&](const std::string& step) {
        dCancelClear(job_id);
        dLog(*d.db, job_id, step, "已取消", "canceled", "用户取消");
        json ev;
        ev["id"] = job_id;
        ev["component"] = component;
        ev["host"] = h.host;
        ev["status"] = "canceled";
        emitEventTo(d, "deploy", ev.dump());
    };

    if (h.secret.empty()) {
        fail("准备", "这台主机没有可用的凭据，请重新保存密码或私钥");
        return;
    }
    dLog(*d.db, job_id, "准备",
         "开始部署 " + component + " " + job.value("version", std::string()) +
             " 到 " + h.user + "@" + h.host + ":" + std::to_string(h.port));

    // 1. 预检：连得上、架构对得上、不是 Windows
    dLog(*d.db, job_id, "预检", "检查连通性与目标架构");
    auto pre = dRemote(conn,
                       "echo \"ARCH=$(uname -m)\"; echo \"UID=$(id -u)\"; "
                       "if command -v systemctl >/dev/null 2>&1 && [ -d /run/systemd/system ]; then "
                       "echo SYSTEMD=1; else echo SYSTEMD=0; fi",
                       30, job_id);
    if (!pre.ok) {
        if (dCanceled(job_id)) { cancel("预检"); return; }
        fail("预检", pre.err + (pre.out.empty() ? "" : " " + hv::trim(pre.out)));
        return;
    }
    auto grab = [&](const char* key) -> std::string {
        std::string k = std::string(key) + "=";
        size_t p = pre.out.find(k);
        if (p == std::string::npos) return std::string();
        p += k.size();
        size_t e = pre.out.find('\n', p);
        return hv::trim(pre.out.substr(p, (e == std::string::npos ? pre.out.size() : e) - p));
    };
    std::string arch = grab("ARCH");
    bool systemd = grab("SYSTEMD") == "1";
    int uid = atoi(grab("UID").c_str());
    std::string pkg_arch = job.value("arch", std::string());
    if (!arch.empty() && !pkg_arch.empty() && arch != pkg_arch) {
        fail("预检", "架构不匹配：安装包是 " + pkg_arch + "，目标是 " + arch);
        return;
    }
    dLog(*d.db, job_id, "预检", "架构 " + arch + "，systemd=" + (systemd ? "1" : "0") +
                                      "，uid=" + std::to_string(uid));

    // 只有装到系统默认目录才强制 root/sudo；自定义前缀按目标目录权限自然失败
    bool system_prefix = prefix == "/opt/rtunnel/agent" || prefix == "/opt/rtunnel/relay" ||
                         prefix == "/opt/rtunnel/client";
    if (uid != 0 && !h.sudo && system_prefix && !no_units) {
        fail("预检", "登录用户不是 root 且没有启用 sudo，无法写入 " + prefix + " 与 systemd");
        return;
    }

    // 2. 传包
    std::string remote_dir = "/tmp/rtunnel-deploy-" + std::to_string(job_id);
    std::string pkg_rel = options.value("pkg_path", std::string());
    std::string local_pkg;
    if (pkg_rel.empty() || !adminRepoPath(d.cfg->file_dir, pkg_rel, local_pkg)) {
        fail("上传", "安装包路径不合法：" + pkg_rel);
        return;
    }
    dLog(*d.db, job_id, "上传", "传输 " + pkg);
    auto mk = dRemote(conn, "mkdir -p " + dQuote(remote_dir), 20, job_id);
    if (!mk.ok) {
        if (dCanceled(job_id)) { cancel("上传"); return; }
        fail("上传", "创建临时目录失败：" + mk.err);
        return;
    }
    auto scp = dUpload(conn, local_pkg, remote_dir + "/" + pkg, job_id);
    if (!scp.ok) {
        if (dCanceled(job_id)) { cancel("上传"); return; }
        fail("上传", "传包失败：" + scp.err + (scp.out.empty() ? "" : " " + hv::trim(scp.out)));
        return;
    }

    // 3. 解包（包内一层目录，--strip-components=1 摊平）
    dLog(*d.db, job_id, "解包", "解压到 " + remote_dir);
    std::string tar_cmd = "cd " + dQuote(remote_dir) + " && tar -xzf " + dQuote(pkg) +
                          " --strip-components=1 -C " + dQuote(remote_dir);
    auto tx = dRemote(conn, tar_cmd, 300, job_id);
    if (!tx.ok) {
        if (dCanceled(job_id)) { cancel("解包"); return; }
        fail("解包", "解压失败：" + tx.err + (tx.out.empty() ? "" : " " + hv::trim(tx.out)));
        return;
    }

    const std::string sudop = dSudoPrefix(h);

    // 4. 写配置（必须在 install.sh --start 之前，agent 会检查 args 文件）
    // agent_devid 在验证阶段还要用（等设备真的连上来），所以放在外层
    std::string agent_devid;
    if (component == "agent") {
        std::string devid = options.value("devid", std::string());
        long long actor_uid = options.value("actor_user_id", (long long)0);
        if (actor_uid <= 0) {
            fail("配置", "没有可用的操作者账号，无法签发设备令牌；请用账号登录后再部署");
            return;
        }

        // 指纹用「刚解包出来的 agent 自己」算：--print-fingerprint 与设备运行时
        // 完全同一条代码路径，避免在 relay 侧再抄一份取网卡/读 machine-id 的逻辑
        // （抄一份就有第二次算错的余地）。
        //
        // 必须带上 sudo：/sys/class/dmi/id/{product_uuid,board_serial,product_serial}
        // 是 0400 root，agent 运行时以 rtunnel 身份读不到，所以指纹只能在安装期由 root
        // 采集后落盘。用登录用户（uid 1002）算出来的指纹会少 DMI 三项，install 一切正常、
        // 服务也起来，但 AUTH 每次都「device fingerprint mismatch」——安装成功、设备永远离线。
        dLog(*d.db, job_id, "配置", "读取设备指纹");
        auto fr = dRemote(conn, sudop + "sh -c " +
                                    dQuote(dQuote(remote_dir + "/bin/rtunnel-agent") +
                                           " --print-fingerprint"),
                          30, job_id);
        std::string fp_hash, fp_src, fp_comp;
        if (fr.ok) {
            size_t pos = 0;
            while (pos < fr.out.size()) {
                size_t nl = fr.out.find('\n', pos);
                std::string line = fr.out.substr(pos, nl == std::string::npos ? std::string::npos
                                                                             : nl - pos);
                pos = (nl == std::string::npos) ? fr.out.size() : nl + 1;
                if (line.compare(0, 12, "fingerprint ") == 0) fp_hash = hv::trim(line.substr(12));
                else if (line.compare(0, 7, "source ") == 0) fp_src = hv::trim(line.substr(7));
                else if (line.compare(0, 11, "components ") == 0) fp_comp = hv::trim(line.substr(11));
            }
        }
        json fpj = json::parse(fp_comp, nullptr, false);
        if (!fr.ok || fp_hash.empty() || !fpj.is_object()) {
            fail("配置", "读取设备指纹失败（目标机上跑不了包里的 agent？）" +
                             (fr.out.empty() ? std::string() : "：" + hv::trim(fr.out)));
            return;
        }
        std::string mac = fpj.value("mac", std::string());
        if (devid.empty() || devid == "auto") {
            std::string got;
            for (char c : mac) {
                if (isxdigit((unsigned char)c)) got += (char)tolower(c);
            }
            if (!dSafeToken(got)) {
                fail("配置", "生成设备 ID 失败：读不到网卡 MAC");
                return;
            }
            devid = got;
        }

        agent_devid = devid;

        // 设备令牌：与一键安装一致，设备连接时用它 + 指纹签到
        std::string dtk_plain, tok_err;
        long long dtk_id = 0;
        std::string tok_name = "部署设备 " + devid;
        if (!d.db->adminTokenCreateDevice(actor_uid, tok_name, variant.empty() ? "web" : variant,
                                        actor, dtk_plain, dtk_id, tok_err)) {
            fail("配置", "签发设备令牌失败：" + tok_err);
            return;
        }
        std::string fp_out, reg_err;
        if (!d.db->deviceRegisterWithToken(devid, dtk_id, fpj.dump(), fpj.value("arch", std::string()),
                                         fpj.value("hostname", std::string()), fp_src, fp_out,
                                         reg_err)) {
            std::string del_err;
            d.db->adminTokenDelete(dtk_id, del_err);
            fail("配置", "登记设备指纹失败：" + reg_err);
            return;
        }
        if (fp_out != fp_hash) {
            std::string del_err;
            d.db->adminTokenDelete(dtk_id, del_err);
            fail("配置", "设备指纹前后不一致（agent 自报 " + fp_hash.substr(0, 16) +
                             "，relay 计算 " + fp_out.substr(0, 16) + "）");
            return;
        }
        dLog(*d.db, job_id, "配置", "设备指纹 " + fp_out.substr(0, 16) + "…（" + fp_src + "）");

        std::string server = options.value("server", std::string());
        std::string allow = options.value("allow", std::string());
        std::string conf_dir = (prefix == "/opt/rtunnel/agent") ? std::string("/opt/data/etc")
                                                                : (prefix + "/etc");
        std::string tok_path = conf_dir + "/rtunnel-agent.token";
        std::string args_path = conf_dir + "/rtunnel-agent.args";
        std::string args = "--devid " + devid + " --server " + server +
                           " --dtk-file " + tok_path;
        if (!allow.empty()) args += " --allow " + allow;
        std::string body = "AGENT_ARGS=" + dQuote(args) + "\n";
        // dtk 单独 0600 落盘，args 只写路径，进程参数里不留明文
        std::string cmd = "umask 077 && mkdir -p " + dQuote(conf_dir) +
                          " && printf '%s\\n' " + dQuote(dtk_plain) + " > " +
                          dQuote(tok_path + ".new") + " && chmod 0600 " +
                          dQuote(tok_path + ".new") + " && mv -f " + dQuote(tok_path + ".new") +
                          " " + dQuote(tok_path) +
                          " && printf %s " + dQuote(body) + " > " + dQuote(args_path + ".new") +
                          " && chmod 0600 " + dQuote(args_path + ".new") + " && mv -f " +
                          dQuote(args_path + ".new") + " " + dQuote(args_path);
        dLog(*d.db, job_id, "配置", "写入 " + args_path + "（devid=" + devid +
                                      " server=" + server + "）");
        auto cr = dRemote(conn, sudop + "sh -c " + dQuote(cmd), 60, job_id);
        if (!cr.ok) {
            std::string del_err;
            d.db->adminTokenDelete(dtk_id, del_err);
            if (dCanceled(job_id)) { cancel("配置"); return; }
            fail("配置", "写 agent 参数失败：" + cr.err + (cr.out.empty() ? "" : " " + hv::trim(cr.out)));
            return;
        }
    } else if (component == "relay") {
        int admin_port = options.value("admin_port", 9443);
        std::string token = options.value("admin_token", std::string());
        bool token_generated = token.empty();
        if (token_generated) token = "rt-" + AdminDb::randomHex(12);
        std::string relay_args = "--admin 0.0.0.0:" + std::to_string(admin_port) +
                                 " --admin-tls-selfsigned --admin-token " + token;
        std::string conf_dir = (prefix == "/opt/rtunnel/relay") ? std::string("/etc/rtunnel")
                                                                : (prefix + "/etc");
        std::string conf = conf_dir + "/relay.env";
        std::string body = "RELAY_ARGS=" + dQuote(relay_args) + "\n";
        std::string cmd = "mkdir -p " + dQuote(conf_dir) + " && printf %s " + dQuote(body) +
                          " > " + dQuote(conf + ".new") + " && chmod 0600 " + dQuote(conf + ".new") +
                          " && mv -f " + dQuote(conf + ".new") + " " + dQuote(conf);
        dLog(*d.db, job_id, "配置", "写入 " + conf + "（管理端口 " +
                                             std::to_string(admin_port) + "）");
        auto cr = dRemote(conn, sudop + "sh -c " + dQuote(cmd), 60, job_id);
        if (!cr.ok) {
            if (dCanceled(job_id)) { cancel("配置"); return; }
            fail("配置", "写 relay 配置失败：" + cr.err + (cr.out.empty() ? "" : " " + hv::trim(cr.out)));
            return;
        }
        if (token_generated)
            dLog(*d.db, job_id, "配置", "管理台初始令牌：" + token + "（登录后请修改）");
    } else if (component == "client") {
        std::string server = options.value("server", std::string());
        if (!server.empty()) {
            // 与 install.sh 一致：默认前缀用 /etc/rtunnel，自定义前缀用 <prefix>/etc
            std::string conf_dir = (prefix == "/opt/rtunnel/client") ? std::string("/etc/rtunnel")
                                                                     : (prefix + "/etc");
            std::string conf = conf_dir + "/client.env";
            std::string body = "RT=\"https://127.0.0.1:9443\"\nATK_FILE=\"" + conf_dir +
                               "/atk\"\nSERVER=\"" + server + "\"\nTOKEN=\"\"\n";
            std::string cmd = "mkdir -p " + dQuote(conf_dir) + " && printf %s " + dQuote(body) +
                              " > " + dQuote(conf + ".new") + " && chmod 0600 " +
                              dQuote(conf + ".new") + " && mv -f " + dQuote(conf + ".new") + " " +
                              dQuote(conf);
            dLog(*d.db, job_id, "配置", "写入 " + conf + "（SERVER=" + server + "）");
            auto cr = dRemote(conn, sudop + "sh -c " + dQuote(cmd), 60, job_id);
            if (!cr.ok) {
                if (dCanceled(job_id)) { cancel("配置"); return; }
                fail("配置", "写 client 配置失败：" + cr.err);
                return;
            }
        }
    }

    // 5. 安装
    std::string inst = "sh " + dQuote(remote_dir + "/install.sh") + " --pkg-dir " + dQuote(remote_dir) +
                       " --prefix " + dQuote(prefix);
    if (component == "agent") {
        inst += " --variant " + dQuote(variant) + " --version " + dQuote(job.value("version", std::string()));
    }
    // 容器/临时前缀里不接管 systemd：只装文件，--no-units 且不自动启动
    if (no_units) {
        inst += " --no-units";
    } else {
        inst += " --start";
    }
    dLog(*d.db, job_id, "安装", "执行包内 install.sh");
    auto in = dRemote(conn, sudop + "sh -c " + dQuote(inst), 600, job_id);
    if (!in.ok) {
        if (dCanceled(job_id)) { cancel("安装"); return; }
        std::string tail = hv::trim(in.out);
        if (tail.size() > 4000) tail = tail.substr(tail.size() - 4000);
        fail("安装", "install.sh 失败（" + in.err + "）：" + tail);
        return;
    }
    {
        std::string tail = hv::trim(in.out);
        if (tail.size() > 4000) tail = tail.substr(tail.size() - 4000);
        dLog(*d.db, job_id, "安装", tail);
    }

    // 6. 重启：install.sh --start 只 enable，已在跑的服务不会换到新二进制/新参数
    uint64_t restart_at_ms = 0;
    if (!no_units) {
        std::string unit = component == "agent" ? "rtunnel-agent"
                         : component == "relay" ? "rtunnel-relay"
                                                : "rtunnel-client-socks";
        std::string restart = "if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; "
                              "then systemctl restart " + unit + " && sleep 2; fi";
        // 记下 relay 时钟：下面确认「上线」时必须是一条重启之后建立的连接，
        // 否则旧进程还没断干净会让检查误判成功（换参数后连不上时尤其明显）。
        restart_at_ms = (uint64_t)std::stoull(callRelayVia(d, [d]() {
            return std::to_string(d.relay->nowMs());
        }));
        dLog(*d.db, job_id, "重启", "systemctl restart " + unit);
        auto rr = dRemote(conn, sudop + "sh -c " + dQuote(restart), 90, job_id);
        if (!rr.ok) {
            if (dCanceled(job_id)) { cancel("重启"); return; }
            fail("重启", "重启服务失败：" + rr.err + (rr.out.empty() ? "" : "：" + hv::trim(rr.out)));
            return;
        }
    }

    // 7. 验证
    dLog(*d.db, job_id, "验证", "确认版本与运行状态");
    std::string verify;
    if (component == "relay") {
        int admin_port = options.value("admin_port", 9443);
        verify = "echo \"VER=$(" + prefix + "/bin/rtunnel-relay --version 2>/dev/null | tr -d '\\r')\"; "
                 "if [ -d /run/systemd/system ]; then systemctl is-active rtunnel-relay 2>/dev/null | "
                 "sed 's/^/SVC=/'; else echo SVC=unknown; fi; "
                 "curl -sk -o /dev/null -w 'HTTP=%{http_code}\\n' https://127.0.0.1:" +
                 std::to_string(admin_port) + "/ 2>/dev/null || echo HTTP=000";
    } else if (component == "agent") {
        verify = "echo \"VER=$(" + prefix + "/bin/rtunnel-agent --version 2>/dev/null | tr -d '\\r')\"; "
                 "if [ -d /run/systemd/system ]; then systemctl is-active rtunnel-agent 2>/dev/null | "
                 "sed 's/^/SVC=/'; else echo SVC=unknown; fi; "
                 "pgrep -f '" + prefix + "/bin/rtunnel-agent' >/dev/null 2>&1 && echo PROC=1 || echo PROC=0; "
                 "if [ -d /run/systemd/system ]; then "
                 "systemctl is-active rtunnel-agent-root 2>/dev/null | sed 's/^/ROOT_SVC=/'; "
                 "echo MAIN_USER=$(systemctl show -p User --value rtunnel-agent); "
                 "echo ROOT_USER=$(systemctl show -p User --value rtunnel-agent-root); "
                 "echo ROOT_PID=$(systemctl show -p MainPID --value rtunnel-agent-root); fi";
    } else {
        verify = "echo \"VER=$(" + prefix + "/bin/rtunnel-client --version 2>/dev/null | tr -d '\\r')\"; "
                 "if [ -d /run/systemd/system ]; then systemctl is-active rtunnel-client-socks 2>/dev/null | "
                 "sed 's/^/SVC=/'; else echo SVC=unknown; fi";
    }
    auto vf = dRemote(conn, verify, 60, job_id);
    std::string vtxt = hv::trim(vf.out);
    dLog(*d.db, job_id, "验证", vtxt.empty() ? "没有返回状态" : vtxt);

    bool svc_ok = true;
    if (no_units) {
        // 明确没接管服务，只看安装出来的版本
        if (vtxt.find("VER=") == std::string::npos || vtxt.find("VER=\n") == 0) svc_ok = false;
    } else {
        if (vtxt.find("SVC=inactive") != std::string::npos ||
            vtxt.find("SVC=failed") != std::string::npos)
            svc_ok = false;
        if (component == "agent" && systemd) {
            if (vtxt.find("PROC=0") != std::string::npos ||
                vtxt.find("ROOT_SVC=active") == std::string::npos ||
                vtxt.find("MAIN_USER=rtunnel") == std::string::npos ||
                vtxt.find("ROOT_USER=root") == std::string::npos ||
                vtxt.find("ROOT_PID=0") != std::string::npos) svc_ok = false;
        }
        if (component == "relay" && vtxt.find("HTTP=000") != std::string::npos) svc_ok = false;
    }
    if (!vf.ok || !svc_ok) {
        fail("验证", "文件装好了但服务没有正常起来：" + vtxt);
        return;
    }

    // 8. 设备侧确认：服务 active 不等于设备能用。
    //    AUTH 被拒（指纹是在别的权限下算的、设备被停用、relay 地址写错）时 systemd 照样 active，
    //    页面却一直离线——部署的目的就是一台在线设备，所以这里等它真的连上。
    //    窗口给 40 秒：低配 ARM 上 systemd 启动 + 首次读取指纹落盘可能要十几秒，
    //    20 秒会把慢板误判成 AUTH 失败并回滚。
    if (component == "agent" && !no_units && !agent_devid.empty()) {
        dLog(*d.db, job_id, "验证", "等待设备连上 relay（" + agent_devid + "）");
        bool online = false;
        for (int i = 0; i < 80; ++i) {
            online = callRelayVia(d, [d, &agent_devid, restart_at_ms]() {
                         DeviceState st;
                         if (!d.relay->deviceState(agent_devid.c_str(), st)) return std::string("0");
                         bool fresh = restart_at_ms == 0 || st.connected_at_ms >= restart_at_ms;
                         return fresh ? std::string("1") : std::string("0");
                     }) == "1";
            if (online) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        if (!online) {
            // 服务没起来和 AUTH 被拒在页面上长得一样（都是「没上线」），所以回滚前
            // 先把设备侧的状态带回来：217/USER（unit 里的 User= 不存在）、退出码、
            // 服务起来后又崩掉，这些只靠 relay 日志永远看不出来。
            auto diag = dRemote(conn,
                "if [ -d /run/systemd/system ]; then "
                "systemctl is-active rtunnel-agent 2>&1 | sed 's/^/SVC=/'; "
                "systemctl status rtunnel-agent --no-pager -l 2>&1 | "
                "grep -E 'Active:|Main PID|Process:|status=' | tail -4; "
                "journalctl -u rtunnel-agent -n 8 --no-pager 2>/dev/null | tail -8; fi",
                20, job_id);
            std::string dtxt = hv::trim(diag.out);
            if (dtxt.size() > 700) dtxt = dtxt.substr(0, 700) + "…";
            if (!dtxt.empty()) dLog(*d.db, job_id, "验证", "设备侧状态：\n" + dtxt);
            dRemote(conn, "rm -rf " + dQuote(remote_dir), 30, job_id);
            std::string hint =
                "服务已启动，但设备 40 秒内没有连上 relay：多半是 AUTH 被拒（指纹/令牌/设备被停用）"
                "或 --server 地址不通。在 relay 日志里搜 `device auth rejected` 确认原因。";
            if (!dtxt.empty()) hint += "\n设备侧：" + dtxt;
            fail("验证", hint);
            return;
        }
        // 服务 active 只证明进程在跑；真正的验收是 agent（rtunnel 身份）能连上
        // root helper 并通过兼容握手。用设备自己上报的 SYSINFO，避免在目标机
        // 依赖 su/sudo 的可用性。
        bool helper_ok = false;
        std::string target_ver = job.value("version", std::string());
        for (int i = 0; i < 40; ++i) {
            std::string si = callRelayVia(d, [d, &agent_devid]() {
                return d.relay->sysinfoOf(agent_devid.c_str(), nullptr);
            });
            auto sj = json::parse(si, nullptr, false);
            if (!sj.is_discarded() && sj.is_object() && sj.value("helper_ok", false) &&
                sj.value("version", std::string()) == target_ver) {
                helper_ok = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        if (!helper_ok) {
            std::string hint =
                "设备已上线，但 root 辅助服务不可用或与主程序不兼容：请检查 "
                "systemctl status rtunnel-agent-root、/opt/rtunnel/agent-root 的执行路径，"
                "并以 root 重装 agent。";
            dRemote(conn, "rm -rf " + dQuote(remote_dir), 30, job_id);
            fail("验证", hint);
            return;
        }
        dLog(*d.db, job_id, "验证", "设备已上线，root 辅助服务可用（priv=helper）");
    }

    // 7. 清理临时目录（失败不算部署失败）
    dRemote(conn, "rm -rf " + dQuote(remote_dir), 30, job_id);

    dCancelClear(job_id);

    std::string okmsg = "部署完成：" + component + " " + job.value("version", std::string()) +
                        " @ " + h.host;
    d.db->deployHostMark(host_id, "ok");
    d.db->deployJobUpdate(job_id, "success", "完成", "", "[" + dNowStamp() + "] " + okmsg + "\n");
    json ev;
    ev["id"] = job_id;
    ev["component"] = component;
    ev["host"] = h.host;
    ev["status"] = "success";
    ev["version"] = job.value("version", std::string());
    emitEventTo(d, "deploy", ev.dump());
    writeAuditAs(d, actor, "deploy.job.success",
            std::to_string(job_id) + " " + component + " " + h.host + " " +
                job.value("version", std::string()));
}

// 部署模块内部接口：主机上下文、安装包描述、SSH 执行封装与作业日志。
//
// 从 api_deploy.cpp 拆出来：deploy_util.cpp 提供实现，api_deploy_hosts.cpp /
// api_deploy_jobs.cpp 只用不实现。这些函数都带 d 前缀，避免与同目录其他模块撞名。
#pragma once

#include "core/admin_server.hpp"
#include "deploy/deploy_ssh.hpp"
#include "device/proxy_util.hpp"
#include "cpputil/json.hpp"

#include <sys/stat.h>

#include <cstddef>
#include <string>
#include <vector>

// 目标主机：id/名称/地址与凭据。secret 只在进程内存里，接口永远不回显。
struct DeployHostCtx {
    long long   id = 0;
    std::string name, host, user, auth, note;
    int         port = 22;
    bool        sudo = false;
    std::string secret;       // 密码或私钥内容（只在内存里）
    std::string secret_path;  // 私钥文件路径（key 认证时用）
    std::string known_hosts;
};

struct StepOut {
    bool        ok = false;
    std::string out;
    std::string err;
};

// 一次作业共用一条 SSH 连接；失败时重新连一次（掉线/空闲被回收）
struct DeployConn {
    DeploySsh   ssh;
    bool        ready = false;
    DeployHostCtx h;
    // 经某台在线设备跳板：连接先走到设备的 TCP 流，再交给 libssh2。
    // 空串表示直连；deps 由作业入口填，只在 ensure 里用。
    std::string via_devid;
    ProxyDeps   deps;
    bool        has_deps = false;

    bool ensure(const std::string& err_prefix, std::string& err) {
        if (ready) return true;
        DeploySshTarget t;
        t.host = h.host;
        t.port = h.port;
        t.user = h.user;
        t.auth = h.auth;
        t.secret = h.secret;
        t.known_hosts = h.known_hosts;
        bool ok = false;
        if (!via_devid.empty() && has_deps) {
            std::string perr;
            int fd = openStreamSocket(deps, via_devid, h.host, h.port, perr);
            if (fd < 0) {
                err = err_prefix + "经设备 " + via_devid + " 连 " + h.host + ":" +
                      std::to_string(h.port) + " 失败：" + perr;
                return false;
            }
            ok = ssh.connectSocket(fd, t, err);
        }
        else {
            ok = ssh.connect(t, err);
        }
        if (!ok) {
            err = err_prefix + err;
            return false;
        }
        ready = true;
        return true;
    }
};

// 安装包：packages/<组件>/<版本>/<架构>/<文件名>
struct PkgInfo {
    std::string name;       // 文件名
    std::string path;       // 文件仓库里的相对路径：packages/<组件>/<版本>/<架构>/<文件名>
    std::string component;  // agent / relay / client
    std::string version;
    std::string arch;
    std::string variant;    // agent: lite/web
    std::string build_type; // debug / release
    std::string link_type;  // static / dynamic
    long long   size = 0;
    long long   mtime_ms = 0;
};

// 取消标志：接口线程写，执行线程在读循环里查
void dCancelAdd(long long job_id);
void dCancelClear(long long job_id);
bool dCanceled(long long job_id);

// ---- HTTP handler（api_deploy_hosts.cpp / api_deploy_jobs.cpp，路由见 api_deploy_routes.cpp）----
void handleDeployHosts(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployHostCreate(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployHostUpdate(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployHostDelete(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployProbe(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployScan(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployPackages(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployPackageUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
void handleDeployJobCreate(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployJobs(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployJobGet(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployJobCancel(const AdminDeps& d, const HttpContextPtr& ctx);
void deployRunJob(const AdminDeps& d, long long job_id);

bool dSafeHost(const std::string& s);
bool dSafeToken(const std::string& s, size_t maxlen = 64);
bool dSafeAbsPath(const std::string& s);
bool dSafePorts(const std::string& s);
std::string dQuote(const std::string& s);
std::string dBaseDir(const std::string& db_path);
bool dEnsureDir(const std::string& path);
bool dWriteFile(const std::string& path, const std::string& data, mode_t mode);
bool dReadFile(const std::string& path, std::string& out);
std::string dNowStamp();
void dFillHost(const std::string& db_path, const nlohmann::json& h, DeployHostCtx& out);
std::string dSudoPrefix(const DeployHostCtx& h);
StepOut dRemote(DeployConn& c, const std::string& cmd, int timeout_s, long long job_id);
StepOut dUpload(DeployConn& c, const std::string& local, const std::string& remote,
                long long job_id);
bool dParsePkg(const std::string& name, PkgInfo& p);
void dWalkPackages(const std::string& dir, const std::string& rel, int depth,
                   std::vector<PkgInfo>& out);
bool dListPackages(const std::string& file_dir, std::vector<PkgInfo>& out);
bool dMkdirP(const std::string& path);
void dLog(AdminDb& db, long long job_id, const std::string& step, const std::string& line,
          const std::string& status = std::string(), const std::string& error = std::string());

// 部署相关路由与权限点（handler 在 api_deploy_hosts.cpp / api_deploy_jobs.cpp）。
#include "core/admin_server.hpp"
#include "deploy/deploy_internal.hpp"

// ---- 路由注册（与上面的 handler 同一模块）----
void AdminServer::registerDeployRoutes() {
    AdminDeps d = deps();
    // 运维 → 部署：SSH/SCP 直连目标主机（凭据只在 relay 本地，接口不回显）
    onRoute(d, "deploy.read", "GET", "/api/v1/deploy/hosts", ::handleDeployHosts);
    onRoute(d, "deploy.write", "POST", "/api/v1/deploy/hosts", ::handleDeployHostCreate);
    onRoute(d, "deploy.write", "PUT", "/api/v1/deploy/hosts/:id", ::handleDeployHostUpdate);
    onRoute(d, "deploy.write", "DELETE", "/api/v1/deploy/hosts/:id", ::handleDeployHostDelete);
    onRoute(d, "deploy.read", "POST", "/api/v1/deploy/hosts/:id/probe", ::handleDeployProbe);
    onRoute(d, "deploy.read", "POST", "/api/v1/deploy/scan", ::handleDeployScan);
    onRoute(d, "deploy.read", "GET", "/api/v1/deploy/packages", ::handleDeployPackages);
    onRoute(d, "deploy.read", "GET", "/api/v1/deploy/jobs", ::handleDeployJobs);
    onRoute(d, "deploy.read", "GET", "/api/v1/deploy/jobs/:id", ::handleDeployJobGet);
    onRoute(d, "deploy.write", "POST", "/api/v1/deploy/jobs", ::handleDeployJobCreate);
    onRoute(d, "deploy.write", "POST", "/api/v1/deploy/jobs/:id/cancel", ::handleDeployJobCancel);
    // 一键安装：签发临时 atk（只能下载安装包），返回可直接粘贴的 curl 命令
    onRoute(d, "deploy.write", "POST", "/api/v1/deploy/install-token", ::handleDeployInstallToken);
    // 一次性下载：600 秒有效、只能取一次；每次调用都会作废该管理员上一条未用链接
    // 可选版本与架构来自文件仓库里已发布的包（agent / client）
    onRoute(d, "deploy.read", "GET", "/api/v1/deploy/download-options",
            ::handleDeployDownloadOptions);
    onRoute(d, "deploy.write", "POST", "/api/v1/deploy/download", ::handleDeployPkgDownload);
    onPublicRoute(d, "GET", "/download/:token", ::handlePkgDownload);
    // 目标机直连：令牌在路径里，不走管理台鉴权；handler 自己校验 purpose=install
    onPublicRoute(d, "GET", "/install/:token", ::handleInstallScript);
    onPublicRoute(d, "GET", "/install/:token/pkg", ::handleInstallPkg);
    // 目标机装之前先登记设备指纹，relay 才能在 AUTH 时核对
    onPublicRoute(d, "POST", "/install/:token/register", ::handleInstallRegister);
    // 安装包上传：复用仓库分片上传，落到 packages/<组件>/<版本>/<架构>/，只需要 deploy.write
    onRoleRoute(d, "deploy.write", "POST", "/api/v1/deploy/packages/:name",
                ::handleDeployPackageUpload);
}

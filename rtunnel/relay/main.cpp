// relay 进程入口：只做三件事——解析参数、按顺序起两块、按相反顺序收尾。
//
// 数据面（RelayServer）不知道管理面存在；管理面（AdminServer）挂到数据面上，
// 由这里负责它的创建与销毁。这样 RTUNNEL_ADMIN=OFF 时数据面可以单独构建运行。
#include "relay_options.hpp"
#include "relay_server.hpp"
#include "relay_update.hpp"

#include <cstdio>
#include <string>

#include "common/logging.hpp"

#if defined(RTUNNEL_WITH_ADMIN)
#include "admin/backend/core/admin_server.hpp"
#endif

namespace {

#if defined(RTUNNEL_WITH_ADMIN)
AdminConfig buildAdminConfig(const AdminOptions& o, const RelayOptions& r,
                             const std::string& proxy_secret) {
    AdminConfig cfg;
    cfg.addr = o.addr;
    cfg.shell_relay_port = r.port;   // 终端 direct 模式连本机 relay，必须与 --port 一致
    cfg.token = o.token;
    cfg.docroot = o.docroot;
    cfg.ca_cert = o.ca_cert;
    cfg.ca_key = o.ca_key;
    cfg.cert_dir = o.cert_dir;
    cfg.file_dir = o.file_dir;
    cfg.proxy_secret = proxy_secret;
    if (!o.db_path.empty()) cfg.db_path = o.db_path;
    cfg.tls_cert = o.tls_cert;
    cfg.tls_key = o.tls_key;
    cfg.tls_selfsigned = o.tls_selfsigned;
    cfg.tls_dir = o.tls_dir;
    cfg.tls_days = o.tls_days;
    cfg.threads = o.threads;
    cfg.allow_plaintext = o.allow_plaintext;
    return cfg;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    RelayOptions relay;
    AdminOptions admin;
    switch (parseRelayOptions(argc, argv, relay, admin)) {
    case OptionsResult::VersionPrinted:
        return 0;
    case OptionsResult::UsageError:
        printRelayUsage(argv[0]);
        return 1;
    case OptionsResult::Ok:
        break;
    }
    logSetJson(relay.log_json);
    if (!relay.log_file.empty()) logSetFile(relay.log_file.c_str(), relay.log_max_mb);

#if !defined(RTUNNEL_WITH_ADMIN)
    if (admin.enabled()) {
        fprintf(stderr, "rtunnel-relay 构建时未包含管理面（RTUNNEL_ADMIN=OFF），"
                        "不能使用 --admin* 参数\n");
        return 4;
    }
#endif

    RelayServer server;
    int rc = server.start(relay);
    if (rc != 0) {
        server.releaseLoop();
        return rc;
    }

    void* admin_handle = nullptr;
#if defined(RTUNNEL_WITH_ADMIN)
    if (admin.enabled()) {
        auto* adm = new AdminServer(&server);
        if (adm->start(buildAdminConfig(admin, relay, server.adminSecret())) != 0) {
            delete adm;
            server.releaseLoop();
            return 4;
        }
        admin_handle = adm;
    }
#endif

    if (admin_handle != nullptr) {
        logf_("[relay] client auth: rtk- token only (签发自管理台接入账号)");
    } else {
        logf_w_("[relay] admin disabled; clients cannot authenticate "
                "(rtk- token required)");
    }

    server.runLoop();

    // 先停管理面（它有自己的 worker 线程，可能回调 relay），再释放事件循环
#if defined(RTUNNEL_WITH_ADMIN)
    if (admin_handle != nullptr) {
        auto* adm = static_cast<AdminServer*>(admin_handle);
        adm->stop();
        delete adm;
    }
#endif
    (void)admin_handle;
    server.releaseLoop();

    // 自更新只负责写空闲槽并切软链，进程按更新退出码正常退出；
    // service 的 Restart=always 会重新拉起软链，启动的就是新版本。
    if (relayUpdateExitRequested()) {
        logf_("[relay] self-update: exit %d for service restart", kRelayUpdateExitCode);
        return kRelayUpdateExitCode;
    }
    return 0;
}

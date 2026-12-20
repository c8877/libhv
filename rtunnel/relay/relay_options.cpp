#include "relay_options.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "hv.h"

#include "common/logging.hpp"

namespace {

// 取下一个参数；缺失时报用法错误（返回 nullptr）
const char* valueOf(int argc, char** argv, int& i) {
    if (i + 1 >= argc) return nullptr;
    return argv[++i];
}

}  // namespace

void printRelayUsage(const char* argv0) {
    fprintf(stderr,
            "Usage: %s [--host H] [--port P] [--allow-all]\n"
            "          [--drain-timeout MS] [--stream-idle SEC]\n"
            "          [--tls-cert crt --tls-key key [--tls-ca ca]]\n"
            "          [--security-profile N]\n"
            "          [--log-level debug|info|warn|error|off] [--verbose]\n"
            "          [--log-file PREFIX [--log-max-mb N]] [--log-json]\n"
            "          [--admin 127.0.0.1:9443 [--admin-token T] [--admin-db PATH]\n"
            "            [--admin-docroot DIR]\n"
            "            [--admin-ca-cert C --admin-ca-key K --admin-cert-dir D]\n"
            "            [--admin-tls-cert C --admin-tls-key K | --admin-tls-selfsigned\n"
            "             [--admin-tls-dir D] [--admin-tls-days N]]\n"
            "            [--admin-threads N] [--admin-allow-plaintext]\n",
            argv0);
}

OptionsResult parseRelayOptions(int argc, char** argv, RelayOptions& relay, AdminOptions& admin) {
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (strcmp(a, "--version") == 0 || strcmp(a, "-v") == 0) {
            printf("%s\n", hv_version());
            return OptionsResult::VersionPrinted;
        }

        // ---- 数据面
        if (strcmp(a, "--port") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.port = atoi(v);
        } else if (strcmp(a, "--host") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.host = v;
        } else if (strcmp(a, "--tls-cert") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.tls_cert = v;
        } else if (strcmp(a, "--tls-key") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.tls_key = v;
        } else if (strcmp(a, "--security-profile") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.security_profile = atoi(v);
            if (relay.security_profile < 0) relay.security_profile = 0;
            if (relay.security_profile > 3) relay.security_profile = 3;
        } else if (strcmp(a, "--tls-ca") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.tls_ca = v;
        } else if (strcmp(a, "--allow-all") == 0) {
            relay.allow_all = true;
        } else if (strcmp(a, "--log-level") == 0) {
            const char* v = valueOf(argc, argv, i);
            int level = v ? logParseLevel(v) : -1;
            if (level < 0) return OptionsResult::UsageError;
            logSetLevel(level);
        } else if (strcmp(a, "--verbose") == 0) {
            logSetLevel(RTLOG_DEBUG);
        } else if (strcmp(a, "--log-file") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.log_file = v;
        } else if (strcmp(a, "--log-json") == 0) {
            relay.log_json = true;
        } else if (strcmp(a, "--log-max-mb") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            int n = atoi(v);
            relay.log_max_mb = n < 0 ? 0u : (unsigned)n;
        } else if (strcmp(a, "--drain-timeout") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.drain_timeout_ms = (uint32_t)atoi(v);
        } else if (strcmp(a, "--stream-idle") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            relay.stream_idle_timeout_ms = (uint32_t)atoi(v) * 1000;

        // ---- 管理面
        } else if (strcmp(a, "--admin") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.addr = v;
        } else if (strcmp(a, "--admin-token") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.token = v;
        } else if (strcmp(a, "--admin-db") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.db_path = v;
        } else if (strcmp(a, "--admin-docroot") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.docroot = v;
        } else if (strcmp(a, "--admin-ca-cert") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.ca_cert = v;
        } else if (strcmp(a, "--admin-ca-key") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.ca_key = v;
        } else if (strcmp(a, "--admin-cert-dir") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.cert_dir = v;
        } else if (strcmp(a, "--admin-file-dir") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.file_dir = v;
        } else if (strcmp(a, "--admin-tls-cert") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.tls_cert = v;
        } else if (strcmp(a, "--admin-tls-key") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.tls_key = v;
        } else if (strcmp(a, "--admin-tls-selfsigned") == 0) {
            admin.tls_selfsigned = true;
        } else if (strcmp(a, "--admin-allow-plaintext") == 0) {
            admin.allow_plaintext = true;
        } else if (strcmp(a, "--admin-tls-dir") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.tls_dir = v;
        } else if (strcmp(a, "--admin-tls-days") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.tls_days = atoi(v);
            if (admin.tls_days <= 0) admin.tls_days = 3650;
        } else if (strcmp(a, "--admin-threads") == 0) {
            const char* v = valueOf(argc, argv, i);
            if (!v) return OptionsResult::UsageError;
            admin.threads = atoi(v);
            if (admin.threads < 1) admin.threads = 1;
            if (admin.threads > 32) admin.threads = 32;
        } else {
            return OptionsResult::UsageError;
        }
    }
    return OptionsResult::Ok;
}

#pragma once
// 管理台 HTTPS 的自签证书：首次启动生成，快到期时自动重签。
// 仅在 WITH_OPENSSL 构建下可用；其余情况返回 false + err。

#include <string>

// 构建是否带 TLS 后端（编译期 + libhv 运行期都在）
bool admin_tls_supported();

// 确保 dir 下有可用的 admin.crt/admin.key：
//   - 已存在且剩余有效期 >= renew_days：直接复用
//   - 否则生成自签证书（EC P-256，SAN 覆盖 localhost/hostname/本机 IP/extra_host）
// 目录权限 0700，私钥 0600。成功返回 true 并回填路径。
bool admin_tls_ensure_selfsigned(const std::string& dir, const std::string& extra_host,
                                 int days, int renew_days,
                                 std::string& cert_path, std::string& key_path,
                                 std::string& err);

// 读取证书剩余天数；文件不可读/无 OpenSSL 时返回 false
bool admin_tls_cert_days_left(const std::string& cert_path, int& days);

// 计算证书 SPKI 的 SHA-256 pin，返回 curl --pinnedpubkey 可用的 "sha256//<base64>"。
// 用于一键安装脚本固定目标 relay 证书，避免用 -k 关闭校验。
bool admin_tls_cert_pin(const std::string& cert_path, std::string& pin, std::string& err);

// 管理台证书详情（安全页展示）：主题/签发者/序列号/有效期/PEM/SPKI pin。
struct AdminTlsCertInfo {
    std::string subject;
    std::string issuer;
    std::string serial;
    std::string pem;
    std::string pin;
    long long   not_before_ms = 0;
    long long   not_after_ms = 0;
    int         days_left = 0;
};
bool admin_tls_cert_info(const std::string& cert_path, AdminTlsCertInfo& out, std::string& err);

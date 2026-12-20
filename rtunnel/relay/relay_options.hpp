#pragma once
// relay 进程的命令行参数。
//
// 分成两份：数据面自己的 RelayOptions，和管理面的 AdminOptions。
// 这样数据面不必知道管理面的存在——relay/main.cpp 负责解析、组装和生命周期，
// RelayServer 只接收已经解析好的 RelayOptions。
#include <cstdint>
#include <string>

struct RelayOptions {
    std::string host = "0.0.0.0";
    int         port = 8443;
    std::string tls_cert;
    std::string tls_key;
    std::string tls_ca;                       // 非空即要求对端证书（mTLS）
    int         security_profile = 1;         // agent 准入等级 0..3，管理面设置可覆盖
    bool        allow_all = false;            // 测试开关：跳过分组鉴权
    uint32_t    drain_timeout_ms = 10000;     // SIGTERM 后等连接收尾的上限
    uint32_t    stream_idle_timeout_ms = 1800000;  // 流空闲回收（0 = 关闭）
    std::string log_file;                     // 非空则同时写文件（stderr 仍保留）
    unsigned    log_max_mb = 32;              // 文件超过该大小轮转成 .1；0 = 不轮转
    bool        log_json = false;             // 每行输出 JSON（stderr 与文件一致）
};

struct AdminOptions {
    std::string addr;          // 空 = 不启动管理面
    std::string token;         // 首次启动的引导令牌
    std::string db_path;
    std::string docroot;       // 前端静态目录（--admin-docroot）
    std::string ca_cert;       // 签发设备证书的 CA
    std::string ca_key;
    std::string cert_dir;      // 证书台账
    std::string file_dir;      // 文件仓库
    std::string tls_cert;      // 管理面 HTTPS 证书
    std::string tls_key;
    std::string tls_dir;
    bool        tls_selfsigned = false;
    int         tls_days = 3650;
    int         threads = 4;
    bool        allow_plaintext = false;   // 显式允许非回环明文监听（--admin-allow-plaintext）

    bool enabled() const { return !addr.empty(); }
};

enum class OptionsResult {
    Ok,
    VersionPrinted,   // 打印版本后应直接退出（部署脚本靠它对齐版本）
    UsageError,       // 参数不认识：已打印用法
};

OptionsResult parseRelayOptions(int argc, char** argv, RelayOptions& relay, AdminOptions& admin);
void          printRelayUsage(const char* argv0);

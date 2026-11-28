#pragma once
// nmap 场景化封装：管理台「局域网」页签把常用参数组合成场景，
// 由设备端执行真正的 nmap，并把普通输出与 grepable 结果一起带回。
//
// 所有参数都在这里校验并拼成 argv，不经过 shell；目标只允许私有 IPv4 网段。

#include <atomic>
#include <string>
#include <vector>

struct NmapPort {
    int         port = 0;
    std::string proto;    // tcp / udp
    std::string state;    // open / closed / filtered
    std::string service;
    std::string version;
};

struct NmapHost {
    std::string            host;
    std::string            name;
    std::string            state;   // up
    std::string            os;
    std::vector<NmapPort>  ports;
};

struct NmapOptions {
    std::string target;                 // a.b.c.d 或 a.b.c.d/len（私有网段）
    std::string profile = "ports";      // discover|ports|service|os|scripts|intense|custom
    int         timing = 4;             // -T0 ~ -T5
    bool        skip_ping = true;       // -Pn
    bool        no_dns = true;          // -n
    bool        open_only = true;       // --open
    bool        reason = true;          // --reason
    bool        traceroute = false;     // --traceroute
    bool        os_guess = false;       // --osscan-guess
    int         max_retries = 2;        // --max-retries
    int         host_timeout_s = 0;     // --host-timeout，0 表示不设
    std::string discovery_method = "default";  // default|icmp|tcp|arp（仅 discover）
    std::string scan_type = "connect";  // connect(-sT) | syn(-sS) | udp(-sU)
    std::string port_mode = "top";      // top(--top-ports) | list(-p)
    int         top_ports = 1000;
    std::string port_list;              // 22,80,1-1024
    bool        version = false;        // -sV
    int         version_intensity = 7;  // --version-intensity
    bool        os_scan = false;        // -O
    std::vector<std::string> script_groups;  // default/safe/discovery/...
    std::vector<std::string> script_names;   // http-title、http-* 等
    std::string script_args;                 // --script-args
    std::string exclude;                     // --exclude，逗号分隔的私有地址
    int         min_rate = 0;                // --min-rate
    int         max_rate = 0;                // --max-rate
    int         timeout_s = 0;               // 0 表示按场景默认
};

struct NmapRunResult {
    bool        ok = false;
    std::string error;
    std::string version;
    std::string command;       // 实际执行的命令行（展示 / 复制用）
    std::string text;          // nmap 普通输出（截断）
    std::string stderr_text;
    long long   duration_ms = 0;
    int         scanned = 0;
    int         hosts_up = 0;
    bool        truncated = false;
    std::vector<NmapHost> hosts;
};

// 设备上是否有可执行的 nmap；version 返回第一行版本信息
bool        nmapAvailable(std::string& version);
std::string nmapPath();

// 参数校验 + 生成 argv。失败时 err 是可直接展示给用户的原因。
bool nmapValidate(const NmapOptions& opt, std::string& err);
bool nmapBuildArgv(const NmapOptions& opt, std::vector<std::string>& argv, std::string& err);
// 合法时返回可复制的命令行，非法时返回空串并把原因写进 err
std::string nmapCommandLine(const NmapOptions& opt, std::string& err);

// 同步执行。cancel 非空时每 100ms 检查一次，置位会杀掉 nmap 进程组。
NmapRunResult nmapRun(const NmapOptions& opt, std::atomic<bool>* cancel = nullptr);

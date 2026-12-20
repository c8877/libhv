#pragma once
// 设备代理共用的 RTNP 帧工具与建流入口。
//
// 这里刻意不依赖 AdminServer/AdminConfig：建流只需要「管理台内部代理密钥」和
// 「本机 relay 的 shell 端口」两项，收成 ProxyDeps 后，调用方不必为了开一条流
// 而把整个管理面配置传进来（也避免这个文件被管理面头文件反向绑架）。
#include <atomic>
#include <string>

#include "common/url_encoding.hpp"
#include <cstdint>
#include <utility>
#include <vector>

struct ProxyDeps {
    std::string proxy_secret;      // 进程内代理密钥（auth_type=3），空表示不走代理认证
    int         shell_relay_port = 0;
    std::string rid;               // 触发本次建流的管理面请求 id（日志关联用，可空）

    ProxyDeps() = default;
    // C++11 下带默认成员初始化的类型不是聚合，显式给构造函数
    ProxyDeps(std::string secret, int port, std::string request_id = std::string())
        : proxy_secret(std::move(secret)), shell_relay_port(port), rid(std::move(request_id)) {}
};

extern std::atomic<int> g_proxy_active;
struct ProxyGuard { ProxyGuard(); ~ProxyGuard(); };

int tcpConnect(const char* host, int port, int timeout_ms);
bool writeAll(int fd, const void* p, size_t n);
bool readAll(int fd, void* p, size_t n);
void put16(std::string& s, uint16_t v);
void put32(std::string& s, uint32_t v);
void sendFrame(int fd, uint8_t type, uint32_t sid, const std::string& payload, uint16_t flags = 0);
void sendData(int fd, uint32_t sid, const std::string& p);
void sendWindow(int fd, uint32_t sid, uint32_t n);
bool recvFrame(int fd, uint8_t& type, uint32_t& sid, std::string& payload);
std::string rtnpStr(const std::string& s);
// 兼容旧名字：实现统一在 common/url_encoding.hpp
inline std::string urlDecode(const std::string& in) { return rturl::decode(in); }
std::string lower(std::string s);
std::string trim(const std::string& s);
int openStream(const ProxyDeps& deps, const std::string& devid, int port, std::string& err);
// 只保留本设备命名空间 d_<devid>_<port>_ 下的 Cookie，去掉前缀后转发给设备。
std::string scopedForwardCookie(const std::string& cookie, const std::string& devid,
                                const std::string& port_s);
// 让设备连它所在子网里的另一台主机（OPEN_LAN）。host 必须是私有 IPv4。
int openStreamTo(const ProxyDeps& deps, const std::string& devid, const std::string& host,
                 int port, std::string& err);
// 把一个设备 TCP 连接伪装成普通 socket：返回本端 fd，直接交给 libssh2 等同步库用。
// 内部线程做 RTNP DATA 帧与字节流的双向搬运；关闭返回的 fd 即可结束。
int openStreamSocket(const ProxyDeps& deps, const std::string& devid, const std::string& host,
                     int port, std::string& err);
int openTtyStream(const ProxyDeps& deps, const std::string& devid, const std::string& path,
                  int baud, int data_bits, char parity, int stop_bits, uint16_t flags, std::string& err);
// 打开设备文件管理流（OPEN_FS）。rw=false 时对方按只读处理。
// root 为空时用设备 fs_root；root="/" 表示以整个文件系统为根（存储插件挂载点浏览）。
int openFsStream(const ProxyDeps& deps, const std::string& devid, bool rw,
                 std::string& err, const std::string& root = std::string());
// 打开插件流（OPEN_PLUGIN），payload 是 {"id","op","params"} 的 JSON 文本
int openPluginStream(const ProxyDeps& deps, const std::string& devid, const std::string& payload,
                     std::string& err, bool* readonly_out = nullptr);

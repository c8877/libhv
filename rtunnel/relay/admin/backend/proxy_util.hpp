#pragma once
#include "admin_server.hpp"
#include <atomic>
#include <string>
#include <cstdint>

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
std::string urlDecode(const std::string& in);
std::string lower(std::string s);
std::string trim(const std::string& s);
std::string dechunk(const std::string& in);
int openStream(const AdminConfig& cfg, const std::string& devid, int port, std::string& err);
// 让设备连它所在子网里的另一台主机（OPEN_LAN）。host 必须是私有 IPv4。
int openStreamTo(const AdminConfig& cfg, const std::string& devid, const std::string& host,
                 int port, std::string& err);
// 把一个设备 TCP 连接伪装成普通 socket：返回本端 fd，直接交给 libssh2 等同步库用。
// 内部线程做 RTNP DATA 帧与字节流的双向搬运；关闭返回的 fd 即可结束。
int openStreamSocket(const AdminConfig& cfg, const std::string& devid, const std::string& host,
                     int port, std::string& err);
int openTtyStream(const AdminConfig& cfg, const std::string& devid, const std::string& path,
                  int baud, int data_bits, char parity, int stop_bits, uint16_t flags, std::string& err);
// 打开设备文件管理流（OPEN_FS）。rw=false 时对方按只读处理。
int openFsStream(const AdminConfig& cfg, const std::string& devid, bool rw, std::string& err);
// 打开设备服务管理流（OPEN_SVC）
int openSvcStream(const AdminConfig& cfg, const std::string& devid, std::string& err);

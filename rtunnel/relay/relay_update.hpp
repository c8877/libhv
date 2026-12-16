#pragma once
// relay 自更新：从安装包取出新二进制写入空闲槽，原子切换软链接后退出进程。
//
// 安装布局固定为两个槽位 + 软链：
//   <prefix>/bin/rtunnel-relay-a
//   <prefix>/bin/rtunnel-relay-b
//   <prefix>/bin/rtunnel-relay -> rtunnel-relay-a | rtunnel-relay-b
// 更新只写「当前软链没指向」的那个槽，rename 切换软链，然后主进程以特定退出码
// 正常收尾退出；由 systemd（Restart=always）或看护脚本重新拉起软链，即新版本。

#include <string>

// 自更新完成后主进程的退出码：语义是「主动退出等拉起」，与 /api/v1/shutdown 的 0 区分。
constexpr int kRelayUpdateExitCode = 75;

// 本机架构（uname -m），用于按架构选包
std::string relayHostArch();

// 当前进程所属安装前缀；不是安装布局启动时返回空串
std::string relaySelfPrefix();

// 当前运行用户能否自行更新（已安装布局 + bin 目录可写）
bool relaySelfWritable(const std::string& prefix, std::string& err);

// 校验仓库里的 relay 安装包并切到另一个槽。成功时 installed_out 为新槽路径。
bool relayInstallSelf(const std::string& pkg_abs, const std::string& version,
                      const std::string& prefix, std::string& installed_out,
                      std::string& err);

// 管理面线程登记「收尾后按更新退出码退出」，主线程退出前检查
void relayMarkUpdateExit();
bool relayUpdateExitRequested();

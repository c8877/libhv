// OTA 安装：校验升级包、跑 install.sh、切软链并延迟重启。
//
// 从 agent_app.cpp 拆出来：这一段和协议分发/文件服务没有耦合，只是用 AgentApp 的
// 会话与 pending 状态，所以按成员函数拆文件，声明仍在 agent_app.hpp。
#pragma once

#include <string>

// 是否 systemd 托管（决定 install.sh 是否带 --no-units、重启用 systemctl 还是自己重启）
bool otaUnderSystemd();
// 设备架构（armv7l / aarch64 / x86_64），用于选包与上报
std::string otaHostArch();

#pragma once
// root 辅助进程（rtunnel-agent-root.service）的客户端与服务端。
//
// 单独成文件是为了让三处复用同一份实现：
//   - agent 核心：只做 probe / helper-id / 调用（不含系统运维业务代码）；
//   - rtunnel-agent-root：提供 socket 服务，把请求分发到静态链接的 sysop 实现；
//   - sysop 插件：需要把需要特权的 op 转给 helper。
#include "cpputil/json.hpp"

#include <string>

namespace rtsysop {

std::string defaultRootSocket();

// 在独立进程里跑 root socket 服务（只由 rtunnel-agent-root 调用）。
int runRootHelper(const std::string& socket_path);

bool rootHelperReady(std::string& err);   // 30 秒内成功过就直接返回 true
bool rootHelperProbe(std::string& err);   // 强制重新探测
const char* rootHelperId();
bool inRootHelper();

// 把 op 转给 helper。失败返回 null，err 给可读原因。
nlohmann::json callRootHelper(const std::string& op, const nlohmann::json& params, std::string& err);

// 让 helper 以 root 打开串口，返回 fd（SCM_RIGHTS 传递）；失败返回 -1。
int rootSerialOpen(const std::string& path, int timeout_ms, std::string& err);

} // namespace rtsysop

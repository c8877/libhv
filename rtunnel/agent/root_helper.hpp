#pragma once
// root 辅助进程（rtunnel-agent-root.service）的客户端与服务端。
//
// 单独成文件是为了让三处复用同一份实现：
//   - agent 核心：只做 probe / helper-id / 调用（不含系统运维业务代码）；
//   - rtunnel-agent-root：提供 socket 服务，把请求分发到静态链接的 sysop 实现；
//   - sysop 插件：需要把需要特权的 op 转给 helper。
#include "cpputil/json.hpp"

#include <string>

struct rt_host_api;

namespace rtsysop {

std::string defaultRootSocket();

// 在独立进程里跑 root socket 服务（只由 rtunnel-agent-root 调用）。
int runRootHelper(const std::string& socket_path);

bool rootHelperReady(std::string& err);   // 30 秒内成功过就直接返回 true
bool rootHelperProbe(std::string& err);   // 强制重新探测
const char* rootHelperId();
// 插件与 agent 可能不是同一次构建，编译期指纹会不一致。由宿主注入当前 agent
// 期望的指纹，插件据此校验 helper，避免升级 agent 后旧插件全部报「不兼容」。
void setHostHelperId(const char* id);
// 插件初始化时调用：把宿主 agent 的 helper 指纹注入本插件（用宿主构建的指纹校验 helper）。
void pluginInitHost(const ::rt_host_api* host);
bool inRootHelper();

// 把 op 转给 helper。失败返回 null，err 给可读原因。
nlohmann::json callRootHelper(const std::string& op, const nlohmann::json& params, std::string& err);

// 让 helper 以 root 打开串口，返回 fd（SCM_RIGHTS 传递）；失败返回 -1。
int rootSerialOpen(const std::string& path, int timeout_ms, std::string& err);

} // namespace rtsysop

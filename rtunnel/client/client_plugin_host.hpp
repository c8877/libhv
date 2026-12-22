#pragma once
// rtunnel-client 插件宿主：与 agent / relay 共用统一插件运行时（plugin/plugin_host.hpp），
// 只是宿主类型为 client、目录与状态文件落在用户目录下。
//
// 目录布局：<plugin_dir>/<id>/versions/<ver>/lib<id>.so、plugin.json、README.md
// 状态文件：<plugin_dir 的上一级>/plugins.json（默认 ~/.rtunnel/plugins.json）

#include <string>

namespace clientplug {

// 默认插件目录：$RTUNNEL_CLIENT_PLUGIN_DIR，否则 ~/.rtunnel/plugins。
std::string defaultDir();

// 幂等；进程启动时调用一次。plugin_dir 为空时用 defaultDir()。
void init(const std::string& plugin_dir = std::string());

// 空闲回收：卸载空闲超过阈值的插件。由事件循环定时器调用。
int reapIdle();

// 标记宿主已停止（下次 init 重新扫描）。
void shutdown();

} // namespace clientplug

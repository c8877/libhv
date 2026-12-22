#pragma once
// relay 插件宿主：统一运行时（plugin/plugin_host.hpp）的 relay 薄封装。
// 每个 relay 进程只有一个实例，kind 固定为 relay；插件目录与状态文件都在
// relay 状态目录（admin.db 所在目录）下，不混入仓库目录 file_dir。
#include <string>

namespace relayplug {

// 初始化宿主（幂等）：state_dir 为 relay 状态目录；RTUNNEL_RELAY_PLUGIN_DIR
// 可覆盖目录（测试隔离），RTUNNEL_RELAY_PLUGIN_IDLE_TTL_MS 可调空闲回收阈值。
void init(const std::string& state_dir);

// 空闲回收：卸载空闲超阈值的插件（不动 enabled）。由管理面任务线程周期调用。
int reapIdle();

// 进程退出前调用；当前只清理宿主标记。
void shutdown();

} // namespace relayplug

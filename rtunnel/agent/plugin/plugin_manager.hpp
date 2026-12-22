#pragma once
// agent 插件宿主的薄封装：统一运行时在 plugin/plugin_host.hpp，这里只注入
// agent 专属能力（root helper 调用与 helper 指纹）并把 kind 固定为 agent。
#include "plugin/plugin_host.hpp"

namespace rtplug {
void initAgent(Config& cfg);
} // namespace rtplug

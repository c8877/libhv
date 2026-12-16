#pragma once
// 插件写 op 的权限点：默认 device.plugin.write，插件可在 ops_json 的 perm 里
// 声明专用权限（如监控采样配置用 device.metrics.write）。与 agent 下发的
// ops[].perm 保持一致，relay 只做服务端强校验。
#include <string>

inline std::string pluginWritePerm(const std::string& plugin, const std::string& op) {
    if (plugin == "sysinfo-metrics" &&
        (op == "series_set" || op == "series_update" || op == "series_add" ||
         op == "series_add_proc" || op == "series_remove")) {
        return "device.metrics.write";
    }
    return "device.plugin.write";
}

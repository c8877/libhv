#pragma once
// 插件写 op 的权限点：默认 device.plugin.write；插件可在 ops_json 的 perm 里声明专用权限
// （如监控采样配置用 device.metrics.write）。
//
// relay 在拿到设备 plugin_list 响应时缓存每个插件 op 声明的 perm（按 devid 维度），
// 写操作校验优先用设备实际声明的 perm；缓存尚未命中时退回内置映射，保证老流程可用。
#include "cpputil/json.hpp"

#include <algorithm>
#include <map>
#include <mutex>
#include <string>

namespace pluginperm {

struct Cache {
    std::mutex mu;
    // devid -> plugin -> op -> perm（空串表示声明了该 op 但未指定专用权限）
    std::map<std::string, std::map<std::string, std::map<std::string, std::string>>> perms;
    // devid -> plugin -> op -> 声明的 timeout_ms（relay 等设备回包要按它放宽）
    std::map<std::string, std::map<std::string, std::map<std::string, int>>> timeouts;
};

inline Cache& cache() {
    static Cache c;
    return c;
}

// 从 plugin_list 响应（{ok:true,data:{items:[{id, ops:[{name, write, perm}]}]}}）更新缓存。
inline void cachePluginList(const std::string& devid, const std::string& body) {
    if (devid.empty() || body.empty()) return;
    auto j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.value("ok", false)) return;
    auto dit = j.find("data");
    if (dit == j.end() || !dit->is_object()) return;
    auto iit = dit->find("items");
    if (iit == dit->end() || !iit->is_array()) return;
    std::map<std::string, std::map<std::string, std::string>> mine;
    std::map<std::string, std::map<std::string, int>> mine_timeout;
    for (const auto& item : *iit) {
        if (!item.is_object()) continue;
        std::string id = item.value("id", std::string());
        auto oit = item.find("ops");
        if (id.empty() || oit == item.end() || !oit->is_array()) continue;
        auto& opmap = mine[id];
        auto& tmap = mine_timeout[id];
        for (const auto& op : *oit) {
            if (!op.is_object()) continue;
            std::string name = op.value("name", std::string());
            if (name.empty()) continue;
            opmap[name] = op.value("perm", std::string());
            int tm = op.value("timeout_ms", 0);
            if (tm > 0) tmap[name] = tm;
        }
    }
    if (mine.empty()) return;
    auto& c = cache();
    std::lock_guard<std::mutex> lk(c.mu);
    for (auto& kv : mine) c.perms[devid][kv.first] = std::move(kv.second);
    for (auto& kv : mine_timeout) c.timeouts[devid][kv.first] = std::move(kv.second);
}

// 设备缓存的声明权限；未命中返回 false。
inline bool cachedWritePerm(const std::string& devid, const std::string& plugin,
                            const std::string& op, std::string& perm) {
    auto& c = cache();
    std::lock_guard<std::mutex> lk(c.mu);
    auto dit = c.perms.find(devid);
    if (dit == c.perms.end()) return false;
    auto pit = dit->second.find(plugin);
    if (pit == dit->second.end()) return false;
    auto oit = pit->second.find(op);
    if (oit == pit->second.end()) return false;
    perm = oit->second;
    return true;
}

// 设备缓存的 op 声明 timeout_ms；未命中返回 false。
inline bool cachedOpTimeoutMs(const std::string& devid, const std::string& plugin,
                              const std::string& op, int& ms) {
    auto& c = cache();
    std::lock_guard<std::mutex> lk(c.mu);
    auto dit = c.timeouts.find(devid);
    if (dit == c.timeouts.end()) return false;
    auto pit = dit->second.find(plugin);
    if (pit == dit->second.end()) return false;
    auto oit = pit->second.find(op);
    if (oit == pit->second.end()) return false;
    ms = oit->second;
    return ms > 0;
}

} // namespace pluginperm

// 内置兜底映射（设备还没上报 plugin_list 时用；以及旧设备 0 没有 ops[].perm）。
inline std::string pluginWritePermFallback(const std::string& plugin, const std::string& op) {
    if (plugin == "sysinfo-metrics" &&
        (op == "series_set" || op == "series_update" || op == "series_add" ||
         op == "series_add_proc" || op == "series_remove")) {
        return "device.metrics.write";
    }
    return "device.plugin.write";
}

// 写操作权限点：优先用设备 plugin_list 里该插件声明的 ops[].perm，没有声明/未缓存用内置兜底。
inline std::string pluginWritePerm(const std::string& devid, const std::string& plugin,
                                   const std::string& op) {
    std::string perm;
    if (pluginperm::cachedWritePerm(devid, plugin, op, perm))
        return perm.empty() ? std::string("device.plugin.write") : perm;
    return pluginWritePermFallback(plugin, op);
}

inline std::string pluginWritePerm(const std::string& plugin, const std::string& op) {
    return pluginWritePermFallback(plugin, op);
}

// 插件 op 的等待时长：优先用设备 plugin_list 声明的 timeout_ms + 2s，
// 上限 125s（插件宿主 timeout_ms 最大 120000），未缓存时退回 33s。
inline int pluginCallWaitMs(const std::string& devid, const std::string& plugin,
                            const std::string& op) {
    int tm = 0;
    if (pluginperm::cachedOpTimeoutMs(devid, plugin, op, tm)) {
        long long w = (long long)tm + 2000;
        if (w < 33000) w = 33000;
        if (w > 125000) w = 125000;
        return (int)w;
    }
    return 33000;
}

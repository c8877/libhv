// 插件 IDE 目标配置：工作模式（mode）与执行权限（permission_mode）独立。
// 旧版（coding-agent 1.4.1 / relay 1.6.270）把权限存在 mode 里；旧权限取值与工作模式取值不相交，读到时自动迁移。
#pragma once

#include <string>

#include "cpputil/json.hpp"

namespace pluginidemode {

inline bool looksLikeLegacyPermission(const std::string& v) {
    static const char* kLegacy[] = {"read-only", "workspace-write", "danger-full-access",
                                    "acceptEdits", "plan", "dontAsk", "bypassPermissions",
                                    "auto", "yolo"};
    for (const char* x : kLegacy)
        if (v == x) return true;
    return false;
}

inline void split(const std::string& mode_in, const std::string& perm_in, std::string& mode,
                  std::string& perm) {
    mode = mode_in;
    perm = perm_in;
    if (!mode.empty() && perm.empty() && looksLikeLegacyPermission(mode)) {
        perm = mode;
        mode.clear();
    }
}

inline void migrate(nlohmann::json& target) {
    if (!target.is_object()) return;
    std::string mode = target.contains("mode") && target["mode"].is_string()
                           ? target["mode"].get<std::string>() : std::string();
    std::string perm = target.contains("permission_mode") && target["permission_mode"].is_string()
                           ? target["permission_mode"].get<std::string>() : std::string();
    split(mode, perm, mode, perm);
    target["mode"] = mode;
    target["permission_mode"] = perm;
}

}  // namespace pluginidemode

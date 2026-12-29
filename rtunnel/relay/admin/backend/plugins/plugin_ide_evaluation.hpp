#pragma once

#include "core/admin_types.hpp"
#include "cpputil/json.hpp"

#include <string>

namespace pluginideeval {

constexpr char kStorageBenchmark[] = "sysinfo-storage-1.3.19-v1";

struct Result {
    bool passed = false;
    bool environment_error = false;
    nlohmann::json report = nlohmann::json::object();
    std::string error;
};

// 在 Relay 内部运行固定 benchmark；只接受已完成盲测作业的 package 制品。
bool run(const AdminDeps& d, const nlohmann::json& job, Result& out);

} // namespace pluginideeval

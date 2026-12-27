// 插件中心入库/部署核心：HTTP handler 与 IDE 流水线共用同一份校验/签名/任务逻辑。
#pragma once

#include "core/admin_types.hpp"
#include "cpputil/json.hpp"

#include <string>

namespace pluginpublish {

// 等价 POST /api/v1/plugins/commit 的核心逻辑；actor 为请求身份快照。
bool commitCore(const AdminDeps& d, const AdminActor& actor, const nlohmann::json& req,
                nlohmann::json& resp, int& status, std::string& err, long long ide_project_id = 0,
                long long ide_feedback_job_id = 0, const std::string& ide_verification = {});

// 等价 POST /api/v1/plugins/deploy 的核心逻辑；actor 为请求身份快照。
bool deployCore(const AdminDeps& d, const AdminActor& actor, const nlohmann::json& req,
                nlohmann::json& resp, int& status, std::string& err);

} // namespace pluginpublish

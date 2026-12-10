#pragma once
// 系统运维各功能插件暴露给宿主/helper 的入口。
#include "cpputil/json.hpp"

#include <string>

namespace rtsysop {

// op 归属；未知 op 返回 nullptr。pluginIdOfGroup 把功能模块映射成插件 id
// （sysop-host / sysop-proc / ...），核心桥接按它找插件。
const char* groupOfOp(const std::string& op);
std::string pluginIdOfGroup(const char* group);

nlohmann::json runGroupHost(const std::string& op, const nlohmann::json& params);
nlohmann::json runGroupProc(const std::string& op, const nlohmann::json& params);
nlohmann::json runGroupSvc(const std::string& op, const nlohmann::json& params);
nlohmann::json runGroupSec(const std::string& op, const nlohmann::json& params);
nlohmann::json runGroupNet(const std::string& op, const nlohmann::json& params);
nlohmann::json runGroupDev(const std::string& op, const nlohmann::json& params);
} // namespace rtsysop

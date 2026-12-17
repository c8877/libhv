// agent 版本匹配与自更新任务创建（设备详情升级入口 + agent 主动检查共用）。
#pragma once

#include "deploy/deploy_internal.hpp"

#include <string>
#include <vector>

// 版本号比较：按 . / - / + 等非数字字符分段，数字段按数值比较，非数字段按字符串比较。
int agentVersionCmp(const std::string& a, const std::string& b);

struct AgentUpgradeMatch {
    bool found = false;
    PkgInfo pkg;                  // 最新匹配包（未匹配时无效）
    std::vector<PkgInfo> packages; // 匹配架构/变体的所有版本，按版本从新到旧
};

// 从文件仓库 packages/ 中选择与设备架构/变体匹配的 agent 包。
// variant 为空时不限变体；arch 为空时不限架构。
bool agentUpgradeMatch(const std::string& file_dir, const std::string& arch,
                       const std::string& variant, AgentUpgradeMatch& out, std::string& err);

// 创建一条 OTA 分发任务（供 agent 自更新检查使用；手动升级仍走 /api/v1/distributions）。
bool agentUpgradeCreateTask(const AdminDeps& d, const std::string& devid,
                            const std::string& device_file_dir, const PkgInfo& pkg,
                            const std::string& actor, long long deadline_ms, long long* task_id,
                            std::string& err);

// 任务线程每 tick 调用：处理 relay 收到的 agent 自更新检查请求。
void agentUpgradeSelfUpdateTick(const AdminDeps& d, long long now);

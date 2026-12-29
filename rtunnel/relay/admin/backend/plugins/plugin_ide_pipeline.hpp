// 插件 IDE 智能开发流水线：generate → skeleton → develop → verify → compile(+修复) → package → publish → deploy。
#pragma once

#include "core/admin_types.hpp"
#include "cpputil/json.hpp"

#include <future>
#include <map>
#include <string>

namespace pluginidepipeline {

// 解析请求里的流水线阶段；新建默认发布部署，续开发默认止于打包。
// 失败返回 false 并给 err。结果写入 out_stages。
bool resolveStages(const nlohmann::json& req, const std::string& kind,
                   const std::string& plugin_id, std::vector<std::string>& out_stages,
                   std::string& err);

// 创建作业并提交后台执行；返回 job_id。
bool start(const AdminDeps& d, const AdminActor& actor, const std::string& actor_label,
           long long& project_id, const nlohmann::json& target_opts, const std::string& intent,
           const std::vector<std::string>& stages, const nlohmann::json& job_target_json,
           long long& job_id, std::string& err,
           const nlohmann::json& prompt_snapshots = nlohmann::json::object());

// 仅返回与已完成作业的打包记录一致的字节。
bool readArtifact(const AdminDeps& d, const nlohmann::json& job, std::string& filename,
                  std::string& sha256, std::string& bytes, std::string& err, bool for_evaluation = false);

bool publishFeedbackArtifact(const AdminDeps& d, const AdminActor& actor, const nlohmann::json& job,
                             const std::string& verification, const std::string& changelog,
                             nlohmann::json& result, int& status, std::string& err);

// 仅当前进程的短 RPC / 本地阶段 future；其余状态全部在 SQLite。
using Pending = std::map<long long, std::shared_future<nlohmann::json>>;
void tick(const AdminDeps& d, long long now, Pending& requests, Pending& workers);

// 供单独 publish/deploy 接口复用自动版本与 publisher 处理。
bool prepareAutoPublishVersion(const AdminDeps& d, const AdminActor& actor, long long project_id,
                               nlohmann::json& state, nlohmann::json& spec,
                               const nlohmann::json& opts, std::string& err);

// 项目编译产物路径与包文件名辅助。
std::string buildDir(const AdminDeps& d, long long project_id, const std::string& version,
                     const std::string& arch);

} // namespace pluginidepipeline

// 设备模块内部接口：列表/能力/查询/执行/路由分文件后，跨文件只在这里声明。
// 与其它模块共用的 handler（handleClients、execOnDeviceIn）在 core/admin_types.hpp。
#pragma once

#include "core/admin_server.hpp"
#include "cpputil/json.hpp"

#include <string>

// 代理设备进程查询（/procs 与单进程详情、信号共用）
int proxyAgentProc(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& devid,
                   const nlohmann::json& req);

void handleAgents(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAgentRename(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAgentDetail(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentCaps(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor);
int handleAgentSysinfo(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentNet(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentScan(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentNmap(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentExec(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
int handleAgentPower(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentDiag(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentStorage(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentProcs(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentProcDetail(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentProcSignal(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentSysop(const AdminDeps& d, const HttpContextPtr& ctx);
int handleAgentPlugin(const AdminDeps& d, const HttpContextPtr& ctx);
int handleSysopMetaGet(const AdminDeps& d, const HttpContextPtr& ctx);
int handleSysopMetaPut(const AdminDeps& d, const HttpContextPtr& ctx);

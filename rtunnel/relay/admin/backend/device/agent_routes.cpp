// 设备路由注册：权限点与 handler 分开文件，但仍在同一模块目录。
#include "core/admin_server.hpp"
#include "device/agents_internal.hpp"

void AdminServer::registerDeviceRoutes() {
    AdminDeps d = deps();
    onRoute(d, "device.view", "GET", "/api/v1/agents", ::handleAgents);
    // operator：详情/会话/文件读写/ACL 读
    onRoute(d, "device.view", "GET", "/api/v1/agents/:devid", ::handleAgentDetail);
    // 设备命名：只改显示名，不影响 devid 与授权
    onRoute(d, "device.rename", "PUT", "/api/v1/agents/:devid/name", ::handleAgentRename);
    onRoute(d, "device.view", "GET", "/api/v1/agents/:devid/metrics/series/config",
            ::adminMetricSeriesCfgGet);
    onRoute(d, "device.metrics.write", "PUT", "/api/v1/agents/:devid/metrics/series/config",
            ::adminMetricSeriesCfgPut);
    onRoute(d, "device.view", "GET", "/api/v1/agents/:devid/metrics/series",
            ::adminMetricSeriesData);
    onRoute(d, "device.view", "GET", "/api/v1/agents/:devid/metrics/history",
            ::adminMetricHistory);
    // 事件流：按连接打开时的权限快照过滤（受限账号只收自己设备的事件）
    onRouteAsync(d, "device.view", "GET", "/api/v1/events", ::adminEventStream);
    onRoute(d, "device.tty.read", "GET", "/api/v1/agents/:devid/ttys", ::adminTtyList);
    onRoute(d, "device.tty.write", "PUT", "/api/v1/agents/:devid/ttys", ::adminTtyPut);
    onRoute(d, "device.tty.write", "DELETE", "/api/v1/agents/:devid/ttys", ::adminTtyDelete);
    onRoute(d, "device.tty.read", "GET", "/api/v1/agents/:devid/ttys/discovered",
            ::adminTtyDiscovered);
    onRoute(d, "device.tty.read", "GET", "/api/v1/ttylogs/:name", ::adminTtyLogDownload);
    // 下面这些要等设备回帧或在设备上跑命令，handler 内部异步等待，必须走 Async 版本
    onRouteAsync(d, "device.view", "GET", "/api/v1/agents/:devid/sysinfo", ::handleAgentSysinfo);
    onRouteAsync(d, "device.view", "GET", "/api/v1/agents/:devid/net", ::handleAgentNet);
    // 经设备扫它所在子网：扫描在设备上跑，结果异步回来，不能同步返回
    onRouteAsync(d, "deploy.read", "POST", "/api/v1/agents/:devid/scan", ::handleAgentScan);
    // 场景化 nmap：扫描可能跑几分钟
    onRouteAsync(d, "deploy.read", "POST", "/api/v1/agents/:devid/nmap", ::handleAgentNmap);
    onRouteAsync(d, "device.proc.read", "GET", "/api/v1/agents/:devid/procs", ::handleAgentProcs);
    onRouteAsync(d, "device.proc.read", "GET", "/api/v1/agents/:devid/procs/:pid",
                 ::handleAgentProcDetail);
    onRouteAsync(d, "device.proc.signal", "POST", "/api/v1/agents/:devid/procs/signal",
                 ::handleAgentProcSignal);
    onRoleRouteAsync(d, "device.exec", "POST", "/api/v1/agents/:devid/exec", ::handleAgentExec);
    // 系统运维查询与控制：读操作走 device.sysop.read，写操作在 handler 内再校验 write
    onRouteAsync(d, "device.sysop.read", "POST", "/api/v1/agents/:devid/sysop", ::handleAgentSysop);
    // 插件：路由层只要求读权限，写 op 在 handler 内再校验 device.plugin.write
    onRouteAsync(d, "device.plugin.read", "POST", "/api/v1/agents/:devid/plugin", ::handleAgentPlugin);
    // 条目的显示名称与备注：存 relay，不写设备
    onRouteAsync(d, "device.sysop.read", "GET", "/api/v1/agents/:devid/sysop/meta", ::handleSysopMetaGet);
    onRouteAsync(d, "device.sysop.meta", "PUT", "/api/v1/agents/:devid/sysop/meta", ::handleSysopMetaPut);
    onRouteAsync(d, "device.view", "GET", "/api/v1/agents/:devid/storage", ::handleAgentStorage);
    onRouteAsync(d, "device.power", "POST", "/api/v1/agents/:devid/power", ::handleAgentPower);
    onRouteAsync(d, "device.diag", "GET", "/api/v1/agents/:devid/diag", ::handleAgentDiag);
    // 逐字段鉴权在 handler 内完成：能力/OTA/串口分别对应不同资源
    // 能力下发要等设备回包（最多 config_wait_ms），不能占着 HTTP worker
    onActorRouteAsync(d, "auth", "PUT", "/api/v1/agents/:devid/caps", ::handleAgentCaps);
    onRoleRoute(d, "device.kick", "POST", "/api/v1/agents/:devid/kick", ::handleKickAgent);
    // 批量下线：逐台回结果，前端显示「成功/失败」；上限与分发的 devids 一致（200 台）
    onRoleRoute(d, "device.kick", "POST", "/api/v1/agents/batch-kick", ::handleBatchKickAgents);
}

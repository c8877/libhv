#pragma once
// 管理面共享类型与 handler 的依赖面。
//
// 每个 api_*.cpp 的 handler 都写成自由函数：
//     void handle_xxx(const AdminDeps& d, const HttpContextPtr& ctx)
// 依赖只有 AdminDeps 里这几项（以及下面声明的鉴权/审计辅助），所以新增或修改
// 一个 handler 不需要动 admin_server.hpp，也不再触发整个管理面重编译。
//
// 未迁移的 handler 仍然是 AdminServer 的成员；它们调用的是同名成员函数，成员
// 函数内部转调这里的自由函数，实现只有一份。

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "http/server/HttpContext.h"
#include "http/server/HttpService.h"
#include "cpputil/json.hpp"

#include "relay/relay_facade.hpp"
#include "relay/audit_log.hpp"
#include "core/admin_db.hpp"
#include "core/admin_settings.hpp"
#include "web/admin_console_ws.hpp"
#include "alerts/admin_alerts.hpp"
#include "core/admin_metrics.hpp"
#include "web/admin_ws.hpp"
#include "device/proxy_util.hpp"

#include <atomic>
#include <memory>
#include "core/admin_runtime.hpp"
#include "core/event_bus.hpp"

struct AdminConfig {
    std::string addr;        // 形如 127.0.0.1:9443
    std::string token;       // 仅首次初始化使用的 token
    std::string docroot;     // 前端磁盘目录（开发用；为空时用内嵌前端，普通构建没有内嵌）
    std::string ca_cert;     // 签发用 CA 证书
    std::string ca_key;      // 签发用 CA 私钥
    std::string cert_dir;    // 证书台账目录（index.txt/revoked.txt/audit.log）
    std::string file_dir;    // 文件管理目录（--admin-file-dir）
    // Web 终端 / 文件 / 服务代理：admin 作为 RTNP client 直连本机 relay。
    // 身份由 relay 启动时生成的进程内密钥认证（auth_type=3），不落盘、不配置。
    std::string proxy_secret;
    int         shell_relay_port = 8443; // direct 模式连接的 relay 端口（本机）
    std::string db_path = "rtunnel-admin.db"; // SQLite 账号库
    // 管理台 TLS：显式证书或自签；都为空时保持明文 HTTP
    std::string tls_cert;                // --admin-tls-cert
    std::string tls_key;                 // --admin-tls-key
    bool        tls_selfsigned = false;  // --admin-tls-selfsigned
    std::string tls_dir;                 // --admin-tls-dir（默认 cert_dir/admin-tls）
    int         tls_days = 3650;         // --admin-tls-days
    int         threads = 4;             // --admin-threads（HTTP worker 数，1..32）
};

struct AdminActor {
    long long   id = 0;          // 0 = bootstrap token
    std::string username;
    std::string role;            // admin / manager / operator / viewer（只用于账号管理层级）
    std::string ip;              // 请求来源地址，审计用
    long long   token_id = 0;    // >0 表示本次请求由 atk- Token 鉴权
    bool        super = false;   // 超级权限组：跳过资源校验
    std::set<std::string> perms; // 有效资源键（权限组并集）
    bool        is_client = false;   // 本次请求来自 rtk_ 接入账号 Token
    long long   client_id = 0;       // 接入账号 id（client_accounts.id）
    long long   tenant_id = 0;       // 接入账号归属租户（0 = 运营方/控制台账号）
    bool        all_devices = false; // 有效授权包含全部设备
    bool        global_scope = false; // 有效授权包含全局权限（仓库/设置/审计等跨设备资源）
    bool        token_scoped = false;// 令牌自带权限组（设备范围需按令牌收窄）
    std::set<std::string> devices;   // 有效设备列表（all_devices 时为空）
    std::string ports;               // 有效端口范围（组级并集，空 = 无端口）
    std::string ai_actor;            // X-Actor: ai:...（模型调用的标记，只影响审计标签）
};

// AI 对话的权限快照：对话跑在独立线程，tl_actor 在那里是空的
struct AiActor {
    bool is_client = false;
    bool super = false;
    bool all_devices = false;
    long long tenant_id = 0;
    std::set<std::string> devices;
    std::set<std::string> perms;
    std::string label;
};

// handler 的依赖面：只放指针，可随处拷贝（AdminServer 在 run 期间才填好值）
// 管理面共享状态：生命周期由 shared_ptr 管，而不是 AdminServer 的成员。
//
// 为什么要独立：一次性的后台作业（等设备回帧、等模型回包、推包）会持有 AdminDeps
// 跑过 stop()。如果这些字段是 AdminServer 的成员，delete AdminServer 就等于把它们
// 一起释放 → 悬垂指针。放进 AdminCore 后，作业手里的 AdminDeps 复制品同时持有
// shared_ptr，AdminServer 先退出也只是少一个引用。
struct AdminCore {
    AdminConfig        cfg;
    AdminDb            db;
    AdminSettings      settings;
    AuditLog           audit;
    EventBus           bus;        // SSE 事件流：审计/设备上下线/会话/任务/告警
    ConsoleWsRegistry  console_ws; // 管理台 WS 会话登记
    TerminalHub        terminal;   // Web 终端/文件/端口 WS 会话表
    AlertState         alert;      // 告警队列与发送统计
    PlaybookState      playbook;   // 自愈剧本队列
    RequestStats       http_stats; // 管理面 HTTP 统计
    std::atomic<int>   dist_active{0};   // 进行中的分发任务数（/metrics 用）
    StopFlag           stop;       // 后台线程停止信号
    TaskGroup          tasks{&stop};     // 一次性后台作业（停机时 join）
    std::string        admin_cert_path;  // 管理台 TLS 证书（自签时为生成路径）
};

struct AdminDeps {
    // 保活：拷贝到后台线程/会话里的 AdminDeps 会让 AdminCore 活到最后一份用完
    std::shared_ptr<AdminCore> core;
    const AdminConfig* cfg = nullptr;
    AdminDb*           db = nullptr;
    AdminSettings*     settings = nullptr;   // 系统配置缓存（admin_settings.hpp）
    ConsoleWsRegistry* console_ws = nullptr; // 管理台 WS 会话登记（admin_console_ws.hpp）
    TerminalHub*       terminal = nullptr;   // Web 终端/文件/端口 WS 会话表（terminal.cpp）
    AlertState*        alert = nullptr;      // 告警队列与发送统计（admin_alerts.hpp）
    PlaybookState*     playbook = nullptr;   // 自愈剧本队列（admin_alerts.hpp）
    StopFlag*          stop = nullptr;       // 后台线程停止信号（admin_runtime.hpp）
    RequestStats*      http_stats = nullptr; // 管理面 HTTP 统计（admin_metrics.hpp）
    std::atomic<int>*  dist_active = nullptr; // 进行中的分发任务数（/metrics 用）
    // 一次性后台作业：停机后提交会被拒绝；禁止在 handler 里直接 std::thread().detach()
    std::function<bool(std::function<void()>)> spawn;
    AuditLog*          audit = nullptr;
    EventBus*          bus = nullptr;
    hv::HttpService*   service = nullptr;
    RelayFacade*       relay = nullptr;   // 未接数据面时为 nullptr

    // 唯一构造入口：指针全部从 core 派生，不存在「半空」的依赖包。
    // 调用点仍是 d.db / d.cfg，语义没变。
    AdminDeps(std::shared_ptr<AdminCore> c, hv::HttpService* sv, RelayFacade* r)
        : core(std::move(c)), service(sv), relay(r) {
        if (!core) return;
        cfg = &core->cfg;
        db = &core->db;
        settings = &core->settings;
        console_ws = &core->console_ws;
        terminal = &core->terminal;
        alert = &core->alert;
        playbook = &core->playbook;
        stop = &core->stop;
        http_stats = &core->http_stats;
        dist_active = &core->dist_active;
        audit = &core->audit;
        bus = &core->bus;
    }
};

using AdminHandler = void (*)(const AdminDeps&, const HttpContextPtr&);
// handler 自己返回状态码（HTTP_STATUS_NEXT / 自己写完响应），用于 SSE、异步回包
using AdminHandlerR = int (*)(const AdminDeps&, const HttpContextPtr&);
// 需要角色（requirePerm 的返回值）的 handler，例如只能 admin 做的签发/回收
using AdminRoleHandler = void (*)(const AdminDeps&, const HttpContextPtr&, const std::string& role);
using AdminRoleHandlerR = int (*)(const AdminDeps&, const HttpContextPtr&, const std::string& role);

// ---- 鉴权与请求身份 ----
// 请求级身份存在 thread_local，handler 里拿到的都是本次请求的副本
AdminActor  currentActorSnapshot();
std::string currentActorLabel();
long long   currentActorId();
bool        permAllowed(const std::string& key);
// 解析本次请求的身份写进请求上下文，返回角色；空串表示未授权
std::string resolveActor(const AdminDeps& d, const HttpContextPtr& ctx);
// 按库里当前授权刷新请求身份（resolveActor 内部会调用，权限变更后也可单独调用）
void        loadActorPermsFrom(const AdminDeps& d);
// need 为空 / "auth" 时只要求登录；返回 0 表示通过，否则是应回给客户端的 HTTP 状态码
int         checkPerm(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& need,
                      std::string& role);

// ---- 设备范围（按当前请求身份）----
// 接入账号的「全部设备」只在租户内成立，列表仍按租户过滤
bool devScopeRestricted();
std::vector<std::string> myDevidsOf(const AdminDeps& d);
bool ownsDevidIn(const AdminDeps& d, const std::string& devid);
// 批量版本：任一设备越界就返回 false 并把第一个越界的设备写进 bad。
// 批量任务的入口都用它，别各自写循环——漏一处就是越权下发。
bool ownsAllDevids(const AdminDeps& d, const std::vector<std::string>& devids, std::string& bad);

// ---- 授权边界（把「能不能授予/修改某个范围」的判断从 handler 里独立出来）----
// 授予：目标范围不能超过自己的权限（资源键、全局、全部设备、设备列表、端口）
std::string grantDeniedIn(const AdminDeps& d, const DbPermScope& want);
// 修改：目标当前范围不能高于自己
std::string manageDeniedIn(const AdminDeps& d, const DbPermScope& target);
// 主体（user/atk/client/rtk）的当前有效范围；主体不存在返回 false
bool subjectScopeIn(const AdminDeps& d, const std::string& type, const std::string& id,
                    DbPermScope& out);
std::string accountDeniedIn(const AdminDeps& d, long long account_id);
// 接入令牌只能操作本租户的接入账号（控制台账号不受限）
std::string accountTenantDeniedIn(const AdminDeps& d, long long account_id);
std::string subjectTenantDeniedIn(const AdminDeps& d, const std::string& type,
                                  const std::string& id);
// 一次校验一组权限组是否都在自己的授予范围内
std::string grantGroupsDeniedIn(const AdminDeps& d, const std::vector<long long>& ids);
// 所有管理账号当前的有效范围（权限组变更前后对比用）
std::map<long long, DbPermScope> snapshotUserScopesIn(const AdminDeps& d);

// ---- 撤权联动（权限变化后断开已收窄的在线会话）----
// token_id > 0 时只关该令牌的会话；users 为空且 token_id <= 0 时什么都不做
int  kickClientsIn(const AdminDeps& d, const std::vector<std::string>& users, long long token_id,
                   const char* reason);
void kickClientsByIdIn(const AdminDeps& d, long long account_id, const char* reason);
// 主体换组后按类型断开已收窄的会话（user→管理台 WS，atk→管理台 WS，client/rtk→接入会话）
void kickSubjectShrunkIn(const AdminDeps& d, const std::string& type, const std::string& id,
                         const DbPermScope& before, const char* reason);
// 权限组变更前后对比：只断开有效权限变小的管理账号
void kickConsoleWsShrunkIn(const AdminDeps& d, const std::map<long long, DbPermScope>& before,
                           const char* reason);

// 设备令牌被删/停用/轮换后，绑在它上面的设备立即踢下线（改设置页/令牌页都用）
void kickDevicesOfDtkIn(const AdminDeps& d, long long dtk_id);

// ---- 审计 ----
void writeAudit(const AdminDeps& d, const std::string& role, const std::string& action,
                const std::string& detail);
void writeAuditEx(const AdminDeps& d, const std::string& action, const std::string& target_type,
                  const std::string& target_id, const std::string& result,
                  const std::string& detail, const std::string& op_id = std::string());

// 后台线程没有请求上下文，用打开时抓取的主体串写审计
void writeAuditAs(const AdminDeps& d, const std::string& who, const std::string& action,
                  const std::string& detail);

// ---- 后台作业回写 ----
// 一次性作业等设备/模型回包时可能已经停机：连接已关，写回只会踩到已释放的 writer。
// 作业里回写响应统一走这里，其它逻辑（落库、审计）不受影响。
//
// 必须在连接自己的 IO 线程上写：HttpResponseWriter 的 state/end 位与
// HttpHandler::HandleHttpRequest 的 isBegin() 判断是无锁共享的，后台线程直接
// ctx->send() 是数据竞争（TSan 可复现：写坏 writer 状态机后进程崩溃）。
namespace admin_send_detail {

struct PostedSend {
    HttpContextPtr ctx;
    std::string    body;
    int            status;   // >0 时在 IO 线程里设置状态码
};

inline void postedSendCb(hevent_t* ev) {
    PostedSend* p = static_cast<PostedSend*>(ev->userdata);
    if (p->ctx) {
        if (p->status > 0) p->ctx->response->status_code = (http_status)p->status;
        p->ctx->send(p->body);
    }
    delete p;
}

}  // namespace admin_send_detail

inline void sendIfRunningStatus(const AdminDeps& d, const HttpContextPtr& ctx, int status,
                                const std::string& body) {
    if (d.stop != nullptr && d.stop->stopped()) return;
    if (!ctx) return;
    hio_t* io = ctx->writer ? ctx->writer->io() : nullptr;
    hloop_t* loop = io ? hevent_loop(io) : nullptr;
    if (loop == nullptr) {
        // 没有连接（单测里的假 ctx）：保持原语义，直接写
        if (status > 0) ctx->response->status_code = (http_status)status;
        ctx->send(body);
        return;
    }
    admin_send_detail::PostedSend* p = new admin_send_detail::PostedSend{ctx, body, status};
    hevent_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.cb = admin_send_detail::postedSendCb;
    ev.userdata = p;
    hloop_post_event(loop, &ev);
}

inline void sendIfRunning(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& body) {
    sendIfRunningStatus(d, ctx, 0, body);
}

inline void sendIfRunning(const AdminDeps& d, const HttpContextPtr& ctx, int status,
                          const std::string& body) {
    sendIfRunningStatus(d, ctx, status, body);
}

// ---- 数据面调用 ----
// 把 fn 投递到 relay 线程执行并等待结果；超时/未接数据面返回 {"error":...} JSON。
// 只能在 HTTP worker 线程调用（不能从 relay 线程自己调，否则死等）。
std::string callRelayVia(const AdminDeps& d, std::function<std::string()> fn);

// ---- 权限变更后刷新数据面缓存 ----
// 权限组/接入策略改完后调用：把库里的规则整份推给 relay（分组 ACL、令牌策略）
void refreshGroupAclIn(const AdminDeps& d);
void refreshTokenCacheIn(const AdminDeps& d);

// ---- 跨模块复用的 handler（同一份实现，声明在这里）----
// 文件上传：仓库上传（api_files 的 POST /files/:name）与部署包上传（api_deploy）共用。
// forced_dir 非空时忽略请求里的 dir，用于「传到固定目录」。
int  adminFileUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role,
                     const std::string& forced_dir);
int  adminFileUpload(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
// ---- WebSocket 辅助 ----
// WS 没有 HttpContext：身份在 open 时按请求解析一次，之后存在会话里。
// 解析失败必须清空 thread_local 身份，否则会沿用同线程上一个请求的身份。
bool wsAuthorizeIn(const AdminDeps& d, const HttpRequestPtr& req, AdminActor& actor,
                   std::string& role);
// 当前请求身份是否具备 key
bool hasPermIn(const AdminDeps& d, const std::string& key);
// 管理台 WS 会话登记（终端/串口/文件/服务/端口代理），撤权时要能主动断开
inline void registerConsoleWsOf(const AdminDeps& d, const WebSocketChannelPtr& ws,
                                const AdminActor& a, const char* kind) {
    if (d.console_ws) d.console_ws->add(ws, a.id, a.token_id, a.username, kind);
}
inline void unregisterConsoleWsOf(const AdminDeps& d, const hv::WebSocketChannel* ws) {
    if (d.console_ws) d.console_ws->remove(ws);
}
// 请求 id：毫秒时间 + 进程内序号，够短、可排序、同一毫秒内不重复。
// HTTP 请求在 preprocessor 生成；WebSocket 升级不走 preprocessor，在 adminWsOpen 生成。
inline std::string newRequestId() {
    static std::atomic<uint64_t> seq(0);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    long long ms = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    char buf[32];
    snprintf(buf, sizeof(buf), "%llx-%04x", (unsigned long long)ms,
             (unsigned)(seq.fetch_add(1) & 0xffff));
    return buf;
}

// 客户端回传的 rid 只接受本进程生成的字符集，避免把任意串写进日志。
inline bool validRequestId(const std::string& s) {
    if (s.size() < 3 || s.size() > 40) return false;
    for (char c : s) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '-')
            continue;
        return false;
    }
    return true;
}

// 当前线程正在处理的请求 id：入口（preprocessor）生成，响应头回带，
// 同一次请求里建的设备流通过 ProxyDeps 带到数据面日志。
inline std::string& requestIdRef() {
    static thread_local std::string id;
    return id;
}

// 反向代理/文件通道连接所需的密钥与本机 relay 端口
inline ProxyDeps proxyDepsOf(const AdminDeps& d) {
    return ProxyDeps{d.cfg ? d.cfg->proxy_secret : std::string(),
                     d.cfg ? d.cfg->shell_relay_port : 0,
                     requestIdRef()};
}

// 设备反向代理（api_proxy.cpp，registerRoutes 直接挂 /device/* 上）
int handleDeviceProxy(const AdminDeps& d, const HttpContextPtr& ctx);

// ---- WebSocket 入口（terminal.cpp 分发到各模块）----
void adminWsOpen(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req);
void adminWsMessage(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg);
void adminWsClose(const AdminDeps& d, const WebSocketChannelPtr& channel);

// WebSocket 各子通道（api_proxy_ws / api_fs_ws / api_tty_ws）
void handleDeviceWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req);
bool handleDeviceWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg);
bool handleDeviceWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel);
bool handleFsWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req);
bool handleSvcWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req);
bool handleAgentWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg);
bool handleAgentWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel);
bool handleTtyWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req);
bool handleTtyWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg);
bool handleTtyWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel);
// 插件数据通道（一条 WS 承载所有卡片的订阅与调用）
bool handlePluginRpcWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req);
bool handlePluginRpcWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg);
bool handlePluginRpcWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel);

bool handlePluginWsOpenIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const HttpRequestPtr& req);
bool handlePluginWsMessageIn(const AdminDeps& d, const WebSocketChannelPtr& channel, const std::string& msg);
bool handlePluginWsCloseIn(const AdminDeps& d, const WebSocketChannelPtr& channel);
// 串口日志下载（api_tty_ws.cpp，api_agents 注册）与每小时清理
void adminTtyLogDownload(const AdminDeps& d, const HttpContextPtr& ctx);
void cleanupTtyLogsIn(const AdminDeps& d);

// SSE 事件流（api_events）：返回 NEXT，连接由 writer + 定时器接管
int  adminEventStream(const AdminDeps& d, const HttpContextPtr& ctx);
// 分钟级指标历史（api_events，api_agents 注册到 /agents/:devid/metrics/history）
void adminMetricHistory(const AdminDeps& d, const HttpContextPtr& ctx);
// 上传进度查询（api_files 的 GET /uploads/:name）
int  adminUploadStatus(const AdminDeps& d, const HttpContextPtr& ctx);
// 文件仓库列表 JSON（api_ai 也用它）
std::string repoListJsonIn(const AdminDeps& d, const std::string& dir, int limit);

// 在设备上跑一次命令（EXEC_REQ）并等结果；ops/playbooks 共用
bool execOnDeviceIn(const AdminDeps& d, const std::string& devid, const std::string& payload,
                    int timeout_ms, nlohmann::json& out, std::string& err);

// 操作作业：命令风险分级与「建 exec 作业」（api_ai 也用它）
int  opsArgvRiskIn(const std::vector<std::string>& argv);
bool opsCreateExecPlanIn(const AdminDeps& d, const std::string& actor,
                         const std::string& actor_type, const std::string& devid,
                         const std::vector<std::string>& argv, const std::string& cwd,
                         int timeout_ms, long long max_bytes, const std::string& idem,
                         long long& out_id, std::string& out_json, std::string& err);

// 中继下发列表：DB 有序列表 → "host:port,..."（保存后与启动时都要用）
bool relayListSpecIn(const AdminDeps& d, std::string& servers);
// 建中继列表同步任务（批次在 task_batches，逐设备行在 tasks，kind='relay'）
void createRelaySyncTaskIn(const AdminDeps& d, const HttpContextPtr& ctx,
                           const nlohmann::json& req);

// ---- 告警与自愈（admin_alerts.hpp + alert_notifier.cpp / api_playbooks.cpp）----
// 采集在告警 worker 里跑，enqueue 只做入队 + 事件流 + 落库 + 驱动规则
void alertEnqueueIn(const AdminDeps& d, const AlertEvent& ev);
// 分发/OTA 任务失败或超时（调度线程调用）
void notifyTaskFailedIn(const AdminDeps& d, long long id, const std::string& devid,
                        const std::string& status, const std::string& err,
                        const std::string& kind);
// 告警 worker 主循环（阻塞到 stop）
void alertLoopIn(const AdminDeps& d);
// 状态 JSON（含队列长度、发送统计、设备在线数）
std::string alertStatusJsonIn(const AdminDeps& d);
// 一条告警是否命中任何启用中的自愈规则（命中则入队）
void playbookOnAlertIn(const AdminDeps& d, const AlertEvent& ev);
// 自愈动作入队（队列上限 64，满了计入 dropped）与串行执行线程
bool playbookEnqueueOpIn(const AdminDeps& d, long long op_id);
void playbookWorkerIn(const AdminDeps& d);

// 串口配置（api_tty.cpp）与指标采样配置（api_metric_series.cpp）：注册在 api_agents
void adminTtyList(const AdminDeps& d, const HttpContextPtr& ctx);
void adminTtyPut(const AdminDeps& d, const HttpContextPtr& ctx);
void adminTtyDelete(const AdminDeps& d, const HttpContextPtr& ctx);
void adminTtyDiscovered(const AdminDeps& d, const HttpContextPtr& ctx);
void adminMetricSeriesCfgGet(const AdminDeps& d, const HttpContextPtr& ctx);
void adminMetricSeriesCfgPut(const AdminDeps& d, const HttpContextPtr& ctx);
void adminMetricSeriesData(const AdminDeps& d, const HttpContextPtr& ctx);
// 把设备的指标采样配置推给 agent（api_metric_series.cpp）
bool pushMetricSeriesConfigIn(const AdminDeps& d, const std::string& devid);
// AI 助手（api_ai.cpp）：配置按账号隔离，工具调用受当前身份的设备范围限制
AiActor aiSnapshotIn(const AdminDeps& d);
void handleAiConfigGet(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiConfigSet(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
void handleAiKeySet(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
void handleAiKeyClear(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
int  handleAiChat(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
int  handleAiTest(const AdminDeps& d, const HttpContextPtr& ctx);
int  handleAiAssist(const AdminDeps& d, const HttpContextPtr& ctx);

// 填表提示词库（ai_forms.cpp）：按 form_key 读/改，页面只报 key
void handleAiForms(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiFormGet(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiFormPut(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor);
void handleAiFormReset(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor);
void handleAiFormVersions(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiFormRestore(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor);
void handleAiAssistAdopt(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor);
void handleAiAssistEdited(const AdminDeps& d, const HttpContextPtr& ctx, const AdminActor& actor);
void handleAiSessions(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiSessionCreate(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiSessionGet(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiSessionRename(const AdminDeps& d, const HttpContextPtr& ctx);
void handleAiSessionDelete(const AdminDeps& d, const HttpContextPtr& ctx);

// 一键安装脚本/注册/安装包与安装令牌（api_install.cpp）
void handleInstallScript(const AdminDeps& d, const HttpContextPtr& ctx);
void handleInstallRegister(const AdminDeps& d, const HttpContextPtr& ctx);
void handleInstallPkg(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployInstallToken(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployDownloadOptions(const AdminDeps& d, const HttpContextPtr& ctx);
void handleDeployPkgDownload(const AdminDeps& d, const HttpContextPtr& ctx);
void handlePkgDownload(const AdminDeps& d, const HttpContextPtr& ctx);

// 接入会话列表（api_agents.cpp 的 GET /clients，api_streams 注册）
void handleClients(const AdminDeps& d, const HttpContextPtr& ctx);

// 踢会话/踢设备（api_ops.cpp；分别在 api_streams、api_agents 注册）
void handleKickStream(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
void handleKickAgent(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);
void handleBatchKickAgents(const AdminDeps& d, const HttpContextPtr& ctx, const std::string& role);

// ---- 事件流 ----
void emitEventTo(const AdminDeps& d, const std::string& type, const std::string& data_json);

// ---- 路由注册 ----
// 需要资源权限的端点：checkPerm 通过后调用 handler，统一返回 200（handler 自己 send）。
void onRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
             AdminHandler h);
void onRoleRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
                 AdminRoleHandler h);
// 不经过管理台鉴权的端点：登录/初始化、目标机直连的安装脚本（凭据在路径里，
// handler 自己校验）。集中在这里是为了让「免鉴权」在路由表里一眼可见。
void onPublicRoute(const AdminDeps& d, const char* method, const char* path, AdminHandler h);
// 需要「当前操作者」的写接口（分发、审批这类要记 actor 的）
using AdminActorHandler = void (*)(const AdminDeps&, const HttpContextPtr&, const AdminActor&);
void onActorRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
                  AdminActorHandler h);
// 同一 handler 按动作名复用（pause/resume/cancel/retry）
using AdminActionHandler = void (*)(const AdminDeps&, const HttpContextPtr&, const std::string&);
void onActionRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
                   const char* action, AdminActionHandler h);
void onRouteAsync(const AdminDeps& d, const char* need, const char* method, const char* path,
                  AdminHandlerR h);
// 要 actor、并且自己写响应的写接口（如能力下发：等设备回包后才知道结果）
using AdminActorHandlerR = int (*)(const AdminDeps&, const HttpContextPtr&, const AdminActor&);
void onActorRouteAsync(const AdminDeps& d, const char* need, const char* method, const char* path,
                       AdminActorHandlerR h);
void onRoleRouteAsync(const AdminDeps& d, const char* need, const char* method, const char* path,
                      AdminRoleHandlerR h);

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

#include <functional>
#include <set>
#include <string>
#include <vector>

#include "http/server/HttpContext.h"
#include "http/server/HttpService.h"
#include "cpputil/json.hpp"

#include "relay/relay_server.hpp"
#include "relay/audit_log.hpp"
#include "admin_db.hpp"
#include "admin_settings.hpp"
#include "admin_console_ws.hpp"
#include "event_bus.hpp"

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

// handler 的依赖面：只放指针，可随处拷贝（AdminServer 在 run 期间才填好值）
struct AdminDeps {
    const AdminConfig* cfg = nullptr;
    AdminDb*           db = nullptr;
    AdminSettings*     settings = nullptr;   // 系统配置缓存（admin_settings.hpp）
    ConsoleWsRegistry* console_ws = nullptr; // 管理台 WS 会话登记（admin_console_ws.hpp）
    AuditLog*          audit = nullptr;
    EventBus*          bus = nullptr;
    hv::HttpService*   service = nullptr;
    RelayServer*       relay = nullptr;   // 未接数据面时为 nullptr

    AdminDeps() = default;
    // C++11 下带默认成员初始化的类型不是聚合，显式给构造函数
    AdminDeps(const AdminConfig* c, AdminDb* a, AdminSettings* st, ConsoleWsRegistry* cw,
              AuditLog* au, EventBus* e, hv::HttpService* sv, RelayServer* r)
        : cfg(c), db(a), settings(st), console_ws(cw), audit(au), bus(e), service(sv), relay(r) {}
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
// 建中继列表同步任务（批量/分批下发，复用 distribution_tasks 的 kind='relay'）
void createRelaySyncTaskIn(const AdminDeps& d, const HttpContextPtr& ctx,
                           const nlohmann::json& req);

// ---- 事件流 ----
void emitEventTo(const AdminDeps& d, const std::string& type, const std::string& data_json);

// ---- 路由注册 ----
// 需要资源权限的端点：checkPerm 通过后调用 handler，统一返回 200（handler 自己 send）。
void onRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
             AdminHandler h);
void onRoleRoute(const AdminDeps& d, const char* need, const char* method, const char* path,
                 AdminRoleHandler h);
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
void onRoleRouteAsync(const AdminDeps& d, const char* need, const char* method, const char* path,
                      AdminRoleHandlerR h);

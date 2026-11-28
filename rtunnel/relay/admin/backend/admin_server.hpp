#pragma once
// relay 管理台后端：HttpServer 用多个 worker 线程跑 HTTP（--admin-threads），
// 请求级身份放 thread_local tl_actor；所有 relay 状态访问经 hloop_post_event
// 投递回 relay 线程执行（promise/future 同步），relay 状态因此永远只在 relay
// 线程被访问，无锁。数据面（/device 代理、终端/文件 WS）另有独立线程，不占
// 管理面 worker。角色：admin（唯一）/ manager / operator / viewer，权限见 api_users.cpp。

#include <functional>
#include <vector>
#include <string>
#include <map>
#include <set>
#include <deque>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <unordered_map>

#include "http/server/HttpServer.h"
#include "http/server/HttpContext.h"
#include "http/server/WebSocketServer.h"

#include "relay/relay_server.hpp"
#include "relay/audit_log.hpp"
#include "admin_types.hpp"
#include "admin_db.hpp"
#include "event_bus.hpp"
#include "proxy_util.hpp"

// 一条待发告警：由采集线程入队，通知线程发送
// 关闭所有进行中的 /device 代理线程并等待退出（api_proxy.cpp）
void adminProxyShutdown();

// 证书台账 → JSON（api_certs.cpp）
std::string certsJson(const AdminDeps& d);

class AdminServer {
public:
    explicit AdminServer(RelayServer* relay) : relay_(relay), server_(&service_) {}

    int  start(const AdminConfig& cfg);
    void stop();

    // 供 terminal.cpp 等协作模块使用
    const AdminConfig& config() const { return cfg_; }
    // 已迁移成自由函数的 handler（api_certs.cpp 等）通过它取依赖
    AdminDeps deps() {
        AdminDeps d(&cfg_, &db_, &settings_, &console_ws_, &terminal_hub_, &alert_state_,
                    &playbook_state_, &stop_, &http_stats_, &dist_active_count_, &audit_, &bus_,
                    &service_, relay_);
        d.spawn = [this](std::function<void()> fn) { spawnWorker(std::move(fn)); };
        return d;
    }
    // 建设备流（终端/文件/服务/跳板）只需要这两项，代理层因此不依赖 AdminConfig
    ProxyDeps proxyDeps() const { return ProxyDeps{cfg_.proxy_secret, cfg_.shell_relay_port}; }
    hv::HttpServer&    httpServer() { return server_; }
    void initTerminal();

private:
    std::string callRelay(std::function<std::string()> fn);
    // 资源鉴权：need 为 perm_resources.key（"auth" 表示只要求登录）
    int         requirePerm(const HttpContextPtr& ctx, const std::string& need, std::string& role);
    // 当前请求的操作者账号 id（0 = bootstrap/未登录）
    long long actorUserId() const;
    // 发布一条事件（线程安全）：写审计的地方顺手发，AI 与页面都从这里订阅
    void        emitEvent(const std::string& type, const std::string& data_json);
    void        refreshGroupAcl();
    void        refreshTokenCache();
    void        registerRoutes();
    // 需要资源权限的端点：requirePerm 通过后调用 handler。handler 自己 send()，
    // 这里统一返回 200（与原 access 辅助一致）。各模块在 api_*.cpp 里用它登记路由。
    void        on(const char* need, const char* method, const char* path,
                   void (AdminServer::*h)(const HttpContextPtr&));
    // 各模块自己的端点：声明在这里，实现在与 handler 同一个 .cpp 末尾
    void        registerAccountRoutes();      // api_users.cpp
    void        registerAccessRoutes();       // api_accounts.cpp
    void        registerAdminTokenRoutes();   // api_admin_tokens.cpp
    void        registerAiRoutes();           // api_ai.cpp
    void        registerAlertRoutes();        // alert_notifier.cpp
    void        registerBillingRoutes();      // api_billing.cpp
    void        registerCertRoutes();         // api_certs.cpp
    void        registerDeployRoutes();       // api_deploy.cpp
    void        registerDeviceRoutes();       // api_agents.cpp
    void        registerDistRoutes();         // api_dist.cpp
    void        registerOpsRoutes();
    void        registerOperationRoutes();  // api_operations.cpp          // api_ops.cpp
    void        registerPermissionRoutes();   // api_permission.cpp
    void        registerPlaybookRoutes();     // api_playbooks.cpp
    void        registerRelayRoutes();        // api_relay.cpp
    void        registerRepoRoutes();         // api_files.cpp
    void        registerSettingsRoutes();     // api_settings.cpp
    void        registerStreamRoutes();       // api_streams.cpp
    void        registerTenantRoutes();       // api_tenant.cpp
    void        registerUsageRoutes();        // api_usage.cpp
    // 前端来源：磁盘目录与内嵌资源可以分别尝试。/ 先后试 admin.html 与 index.html，
    // 必须先两个都查完磁盘再查内嵌，否则内嵌的 admin.html 会盖掉磁盘的 index.html。
    enum AdminWebSource { kAdminWebBoth = 0, kAdminWebDiskOnly, kAdminWebEmbeddedOnly };
    int         serveFrontend(const HttpContextPtr& ctx, const char* name, const char* ctype,
                              int source = kAdminWebBoth);

    // 后台 worker（api_dist.cpp / api_relay.cpp）：由 spawnWorker 托管，stop 时 join
    void distLoop();
    void distTick();
    void relaySyncLoop();
    void relaySyncTick();
    // 中继地址字典：DB 有序列表 → "h:p,..."（启动与保存后应用）
    bool relayListSpec(std::string& servers);
    // 中继同步任务（api_relay.cpp）
    void createRelaySyncTask(const HttpContextPtr& ctx, const nlohmann::json& req);

    // 设置缓存（api_settings.cpp）：运行期改设置都走 setSettingCached，否则读到旧值
    void loadSettings();
    bool setSettingCached(const std::string& key, const std::string& val, const std::string& by);
    int  settingInt(const std::string& key, int def);
    std::string settingStr(const std::string& key, const std::string& def);
    // 每小时清理：审计 JSONL、上传分片
    void cleanupAudit(int days);
    void cleanupUploads();

    RelayServer*    relay_;
    hv::HttpService service_;
    hv::HttpServer  server_;
    AdminConfig     cfg_;
    AdminDb          db_;
    AuditLog        audit_;
    EventBus        bus_;        // SSE 事件流：审计/设备上下线/会话/任务/告警
    AdminSettings settings_;
    std::map<long long, uint32_t> dist_active;   // task id -> relay tid
    std::set<std::string> dist_busy_dev;
    std::atomic<int>      dist_active_count_{0};  // 仅供 /metrics 近似读取（每秒更新）

    // 后台 worker：统一受 stop() 管理，避免 detached 线程在析构后访问 this
    StopFlag                stop_;
    std::vector<std::thread> workers_;
    std::mutex              worker_mu_;
    void spawnWorker(std::function<void()> fn);
    bool waitStop(int ms);       // 等待 ms；stop 请求时立即返回 true
    void joinWorkers();

    // 管理面 HTTP 统计（pre/postprocessor 写入，/metrics 读取）
    RequestStats            http_stats_;

    // Web 终端
    hv::WebSocketService ws_service_;
    TerminalHub             terminal_hub_;   // Web 终端/文件/端口 WS 会话表（terminal.cpp）
    // 管理台 WS 主体（所有 WS 入口共用，key 为 channel 指针，value 里存 weak 避免续命）
    // 管理台 WS 会话登记（实现见 admin_console_ws.cpp）
    ConsoleWsRegistry console_ws_;

public:
    // 分发任务失败/超时（dist_scheduler 调用，随时可能来自 worker 线程）

private:
    // 告警与自愈剧本的共享状态（见 admin_alerts.hpp）
    AlertState      alert_state_;
    PlaybookState   playbook_state_;
};

// 角色权重：viewer=1 operator=2 admin=3


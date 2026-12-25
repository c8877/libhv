#pragma once
#include <future>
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
#include <memory>

#include "http/server/HttpServer.h"
#include "http/server/HttpContext.h"
#include "http/server/WebSocketServer.h"

#include "relay/relay_facade.hpp"
#include "relay/audit_log.hpp"
#include "core/admin_types.hpp"
#include "core/admin_db.hpp"
#include "core/event_bus.hpp"
#include "ops/task_core.hpp"
#include "ops/task_engine.hpp"
#include "device/proxy_util.hpp"

// 一条待发告警：由采集线程入队，通知线程发送
// 关闭所有进行中的 /device 代理线程并等待退出（api_proxy.cpp）
void adminProxyShutdown();

// 证书台账 → JSON（api_certs.cpp）
std::string certsJson(const AdminDeps& d);

class AdminServer {
public:
    explicit AdminServer(RelayFacade* relay)
        : relay_(relay), server_(&service_), core_(std::make_shared<AdminCore>()) {
        // 异步 AI 请求会经设备插件跑 CLI，单次最多 120s、失败重试后可达数分钟；
        // libhv 默认 75s keepalive 会在响应发出前断开连接，长请求至少要覆盖重试窗口。
        service_.keepalive_timeout = 300000;
    }

    int  start(const AdminConfig& cfg);
    void stop();

    // 供 terminal.cpp 等协作模块使用
    const AdminConfig& config() const { return core_->cfg; }
    // 已迁移成自由函数的 handler（api_certs.cpp 等）通过它取依赖
    AdminDeps deps() {
        AdminDeps d(core_, &service_, relay_);
        TaskGroup* tg = &core_->tasks;
        d.spawn = [tg](std::function<void()> fn) { return tg->spawn(std::move(fn)); };
        return d;
    }
    // 建设备流（终端/文件/服务/跳板）只需要这两项，代理层因此不依赖 AdminConfig
    ProxyDeps proxyDeps() const {
        return ProxyDeps{core_->cfg.proxy_secret, core_->cfg.shell_relay_port};
    }
    hv::HttpServer&    httpServer() { return server_; }
    void initTerminal();

private:
    std::string callRelay(std::function<std::string()> fn);
    // 发布一条事件（线程安全）：写审计的地方顺手发，AI 与页面都从这里订阅
    void        emitEvent(const std::string& type, const std::string& data_json);
    void        refreshGroupAcl();
    void        refreshTokenCache();
    void        registerRoutes();
    // 各模块自己的端点：声明在这里，实现在与 handler 同一个 .cpp 末尾
    void        registerAccountRoutes();      // api_users.cpp
    void        registerAccessRoutes();       // api_accounts.cpp
    void        registerAdminTokenRoutes();   // api_admin_tokens.cpp
    void        registerAiRoutes();           // api_ai.cpp
    void        registerAlertRoutes();        // alert_notifier.cpp
    void        registerBillingRoutes();      // api_billing.cpp
    void        registerCertRoutes();         // api_certs.cpp
    void        registerDeployRoutes();       // deploy/api_deploy_routes.cpp
    void        registerPluginRoutes();       // plugins/api_plugins.cpp
    void        registerPluginDeveloperRoutes();  // plugins/api_plugin_developers.cpp
    void        registerPluginReviewRoutes();     // plugins/api_plugin_review.cpp
    void        registerPluginTaxonomyRoutes();   // plugins/api_plugin_taxonomy.cpp
    void        registerPluginReviewsRoutes();    // plugins/api_plugin_reviews.cpp
    void        registerPluginRankRoutes();       // plugins/api_plugin_rank.cpp
    void        registerPluginIdeRoutes();        // plugins/api_plugin_ide.cpp
    void        registerRelayPluginRoutes();  // plugins/api_relay_plugins.cpp
    void        registerDeviceRoutes();       // api_agents.cpp
    void        registerDistRoutes();         // api_dist.cpp
    void        registerTaskRoutes();       // ops/api_tasks.cpp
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

    // 任务调度（ops/task_engine.cpp）：一个线程推进所有 kind，由 spawnWorker 托管
    void taskLoop();
    // 各阶段的 tick 由 start() 注册进 task_engine_，这里只保留实现
    void distTick(long long now);        // file/ota 行级状态机（deploy/dist_scheduler.cpp）
    void pluginTick(long long now);      // 插件批量部署（plugins/plugin_scheduler.cpp）
    void idePipelineTick(long long now); // IDE 异步流水线调度
    void relayBatchTick(long long now);  // 中继下发：批次推进（relay/relay_sync.cpp）
    void relaySyncTick(long long now);   // 中继下发：逐设备行
    // 任务收尾的统一出口：失败按策略重试或终止并记事件；成功写库并发事件。
    // 返回 true 表示已进入终态。
    bool taskFail(long long id, const std::string& kind, const std::string& target,
                  int attempt, int max_attempts, long long deadline_ms,
                  const std::string& err, long long sent, const TaskRetryPolicy& policy,
                  bool timeout, bool retryable, long long now);
    void taskFinishOk(long long id, const std::string& kind, const std::string& target,
                      int attempt, long long sent, long long now,
                      const std::string& version = std::string());
    // 中继地址字典：DB 有序列表 → "h:p,..."（启动与保存后应用）
    bool relayListSpec(std::string& servers);
    // 设置缓存（api_settings.cpp）：运行期改设置都走 setSettingCached，否则读到旧值
    void loadSettings();
    bool setSettingCached(const std::string& key, const std::string& val, const std::string& by);
    int  settingInt(const std::string& key, int def);
    // 每小时清理：审计 JSONL、上传分片
    void cleanupAudit(int days);
    void cleanupUploads();

    RelayFacade*    relay_;
    hv::HttpService service_;
    hv::HttpServer  server_;
    // 所有会被 handler / 后台线程共享的状态都在这里；AdminDeps 持有同一个 shared_ptr，
    // 所以本对象先析构也不会让作业手里的指针悬垂。
    std::shared_ptr<AdminCore> core_;

    // 分发调度自己的簿记（只在 relay 线程的 distTick 里读写）
    std::map<long long, uint32_t> dist_active;   // task id -> relay tid
    std::set<std::string> dist_busy_dev;

    // 任务阶段表：start() 里按「批次 -> 行级」顺序注册
    TaskEngine task_engine_;
    std::map<long long, std::shared_future<nlohmann::json>> ide_requests_, ide_workers_;
    long long  relay_plugin_reap_ms_ = 0;   // relay 插件空闲回收上次检查时间

    // 常驻后台 worker：统一受 stop() 管理，避免 detached 线程在析构后访问 this
    std::vector<std::thread> workers_;
    std::mutex              worker_mu_;
    void spawnWorker(std::function<void()> fn);
    bool waitStop(int ms);       // 等待 ms；stop 请求时立即返回 true
    void joinWorkers();

    // Web 终端
    hv::WebSocketService ws_service_;

public:
    // 分发任务失败/超时（dist_scheduler 调用，随时可能来自 worker 线程）
};

// 角色权重：viewer=1 operator=2 admin=3


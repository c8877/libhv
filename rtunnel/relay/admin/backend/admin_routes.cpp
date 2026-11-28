// 管理台路由注册
#include "admin_server.hpp"
#include "admin_web_assets.hpp"

#include "cpputil/json.hpp"

#include <chrono>

static uint64_t routeNowUs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void AdminServer::on(const char* need, const char* method, const char* path,
                     void (AdminServer::*h)(const HttpContextPtr&)) {
    service_.Handle(method, path, [this, need, h](const HttpContextPtr& ctx) {
        std::string role;
        int rc = requirePerm(ctx, need, role);
        if (rc) return rc;
        (this->*h)(ctx);
        return 200;
    });
}

void AdminServer::registerRoutes() {
    // 请求计数与耗时：只在 pre/postprocessor 里碰原子变量，
    // 业务 handler 不感知；异步接口（返回 NEXT）统计的是 handler 派发耗时。
    static thread_local uint64_t tl_req_start_us = 0;
    static thread_local bool     tl_req_timed = false;
    service_.preprocessor = [this](const HttpContextPtr&) {
        tl_req_start_us = routeNowUs();
        tl_req_timed = true;
        http_req_total_.fetch_add(1, std::memory_order_relaxed);
        http_inflight_.fetch_add(1, std::memory_order_relaxed);
        return (int)HTTP_STATUS_NEXT;
    };
    service_.postprocessor = [this](const HttpContextPtr& ctx) {
        if (tl_req_timed) {
            uint64_t us = routeNowUs() - tl_req_start_us;
            http_us_total_.fetch_add(us, std::memory_order_relaxed);
            if (us >= 1000000) http_slow_total_.fetch_add(1, std::memory_order_relaxed);
            http_inflight_.fetch_sub(1, std::memory_order_relaxed);
            tl_req_timed = false;
        }
        // /device 的响应由数据面线程写，状态码也在那边设置；这里不读，
        // 避免和代理线程并发改 response。其余路由照常按状态码分桶。
        bool device_proxy = ctx->request && ctx->request->path.compare(0, 8, "/device/") == 0;
        if (device_proxy) {
            http_req_2xx_.fetch_add(1, std::memory_order_relaxed);
        } else {
            int code = ctx->response ? (int)ctx->response->status_code : 0;
            if (code >= 500) http_req_5xx_.fetch_add(1, std::memory_order_relaxed);
            else if (code >= 400) http_req_4xx_.fetch_add(1, std::memory_order_relaxed);
            else http_req_2xx_.fetch_add(1, std::memory_order_relaxed);
        }
        return (int)HTTP_STATUS_NEXT;
    };

    // 其余端点按模块注册：各自在 api_*.cpp 里，和 handler 放在一起
    registerAccountRoutes();
    registerAccessRoutes();
    registerAdminTokenRoutes();
    registerAiRoutes();
    registerAlertRoutes();
    registerBillingRoutes();
    registerCertRoutes();
    registerDeployRoutes();
    registerDeviceRoutes();
    registerDistRoutes();
    registerOpsRoutes();
    registerOperationRoutes();
    registerPermissionRoutes();
    registerPlaybookRoutes();
    registerRelayRoutes();
    registerRepoRoutes();
    registerSettingsRoutes();
    registerStreamRoutes();
    registerTenantRoutes();
    registerUsageRoutes();

    auto devproxy = [this](const HttpContextPtr& ctx) {
        return handleDeviceProxy(ctx);
    };
    service_.Handle("GET", "/device/*", devproxy);
    service_.Handle("POST", "/device/*", devproxy);
    service_.Handle("PUT", "/device/*", devproxy);
    service_.Handle("DELETE", "/device/*", devproxy);
    service_.Handle("OPTIONS", "/device/*", devproxy);
    service_.Handle("HEAD", "/device/*", devproxy);
    // OpenAPI：构建前端时由 api-docs.js 生成（dist/openapi.json），此处只负责按来源提供。
    // MCP / 其它工具靠它拿到工具清单，不另写一份 schema。
    // 不鉴权：与管理台首页同级；真正调接口仍需 atk 与权限组。
    service_.Handle("GET", "/api/v1/openapi.json", [this](const HttpContextPtr& ctx) {
        int rc = serveFrontend(ctx, "openapi.json", "application/json", kAdminWebDiskOnly);
        if (rc == HTTP_STATUS_NOT_FOUND)
            rc = serveFrontend(ctx, "openapi.json", "application/json", kAdminWebEmbeddedOnly);
        return rc;
    });
    service_.GET("/", [this](const HttpContextPtr& ctx) {
        // 两个名字都要在同一来源里找完，再换下一个来源，避免内嵌 admin.html
        // 抢在磁盘 index.html 前面
        int rc = serveFrontend(ctx, "admin.html", "text/html", kAdminWebDiskOnly);
        if (rc == HTTP_STATUS_NOT_FOUND)
            rc = serveFrontend(ctx, "index.html", "text/html", kAdminWebDiskOnly);
        if (rc == HTTP_STATUS_NOT_FOUND)
            rc = serveFrontend(ctx, "admin.html", "text/html", kAdminWebEmbeddedOnly);
        if (rc == HTTP_STATUS_NOT_FOUND)
            rc = serveFrontend(ctx, "index.html", "text/html", kAdminWebEmbeddedOnly);
        // 两种来源都没有：给一条能照着做的提示，而不是 hv 的空白 404
        if (rc == HTTP_STATUS_NOT_FOUND && cfg_.docroot.empty() && !adminWebAssetsAvailable()) {
            ctx->response->status_code = HTTP_STATUS_NOT_FOUND;
            ctx->response->content_type = http_content_type_enum("text/plain");
            ctx->response->body =
                "admin frontend not deployed: start relay with --admin-docroot <web/dist>, "
                "or use rtunnel-relay-embedded (built with -DRTUNNEL_ADMIN_WEB=ON)\n";
            return 404;
        }
        return rc;
    });
    // 前端静态产物（Vite）
    auto static_asset = [this](const HttpContextPtr& ctx) {
        std::string path = ctx->path();
        auto ends_with = [&path](const char* suffix) {
            size_t n = strlen(suffix);
            return path.size() >= n && path.compare(path.size() - n, n, suffix) == 0;
        };
        const char* ctype = "application/javascript";
        if (ends_with(".css")) ctype = "text/css";
        else if (ends_with(".json")) ctype = "application/json";
        else if (ends_with(".svg")) ctype = "image/svg+xml";
        else if (ends_with(".png")) ctype = "image/png";
        else if (ends_with(".ico")) ctype = "image/x-icon";
        else if (ends_with(".woff2")) ctype = "font/woff2";
        else if (ends_with(".woff")) ctype = "font/woff";
        else if (ends_with(".ttf")) ctype = "font/ttf";
        int rc = serveFrontend(ctx, path.c_str() + 1, ctype);
        if (rc == 200) ctx->response->headers["Cache-Control"] = "public, max-age=31536000, immutable";
        return rc;
    };
    service_.GET("/assets/*", static_asset);
}

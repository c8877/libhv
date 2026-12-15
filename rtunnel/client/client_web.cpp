// rtunnel-client 本地控制台。
//
// HTTP 线程只做参数校验和 JSON 收发；所有对会话/监听/串口的读写都通过
// ClientApp::webCall 投递到 client 自己的事件循环，避免与隧道帧处理并发。
#include "client_web.hpp"
#include "client_app.hpp"
#include "client_web_html.hpp"
#include "common/gzip_util.hpp"
#include "common/http_encoding.hpp"
#include "common/local_web.hpp"

#include "HttpServer.h"
#include "HttpService.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

using namespace hv;

namespace {

HttpServer*  g_server = nullptr;
HttpService* g_service = nullptr;

rtweb::WebAsset g_page{kClientWebBlob, kClientWebBlobLen, kClientWebBlobGzip};

int servePage(HttpRequest* req, HttpResponse* resp) {
    if (g_page.len == 0) {
        resp->status_code = HTTP_STATUS_NOT_FOUND;
        resp->content_type = TEXT_HTML;
        resp->body = "client web asset missing";
        return HTTP_STATUS_NOT_FOUND;
    }
    return rtweb::serveAsset(req, resp, g_page, TEXT_HTML, "no-store");
}

// 浏览器发起的跨站写请求：Origin 必须与 Host 完全一致。
// 没有 Origin 的请求（curl、脚本）不做限制，只受回环/令牌约束。
bool sameOrigin(HttpRequest* req) {
    return rtweb::originMatchesHost(req->GetHeader("Origin"), req->GetHeader("Host"));
}

int sendJson(HttpResponse* resp, int code, const std::string& body) {
    resp->status_code = (http_status)code;
    resp->content_type = APPLICATION_JSON;
    resp->SetHeader("Cache-Control", "no-store");
    resp->SetHeader("X-Content-Type-Options", "nosniff");
    resp->body = body;
    return code;
}

int reject(HttpResponse* resp, int code, const std::string& error) {
    std::string body = "{\"ok\":false,\"error\":\"" + error + "\"}";
    return sendJson(resp, code, body);
}

struct WebCtx {
    WebCtx(ClientApp* a, const std::string& t) : app(a), token(t) {}
    ClientApp*  app;
    std::string token;
};

bool authorized(const WebCtx* ctx, HttpRequest* req) {
    if (ctx->token.empty()) return true;
    std::string got = req->GetHeader("X-Rtunnel-Token");
    if (got.empty()) got = req->GetParam("token");
    return got == ctx->token;
}

int handleStatus(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!sameOrigin(req)) return reject(resp, 403, "origin not allowed");
    if (!authorized(ctx, req)) return reject(resp, 401, "token required");
    ClientApp* app = ctx->app;
    std::string body = app->webCall([app]() { return app->webStatusJson(); });
    if (body.empty()) return reject(resp, 503, "client busy");
    return sendJson(resp, 200, body);
}

int handleDevices(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!sameOrigin(req)) return reject(resp, 403, "origin not allowed");
    if (!authorized(ctx, req)) return reject(resp, 401, "token required");
    ClientApp* app = ctx->app;
    std::string body = app->webCall([app]() { return app->webDevicesJson(); });
    if (body.empty()) return reject(resp, 503, "client busy");
    return sendJson(resp, 200, body);
}

int handleDeviceDetail(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!sameOrigin(req)) return reject(resp, 403, "origin not allowed");
    if (!authorized(ctx, req)) return reject(resp, 401, "token required");
    std::string devid = req->GetParam("devid");
    if (devid.empty()) return reject(resp, 400, "缺少 devid");
    ClientApp* app = ctx->app;
    std::string body = app->webCall([app, devid]() { return app->webDeviceJson(devid); });
    if (body.empty()) return reject(resp, 503, "client busy");
    return sendJson(resp, 200, body);
}

int handleCommand(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp, const char* op) {
    if (!sameOrigin(req)) return reject(resp, 403, "origin not allowed");
    if (!authorized(ctx, req)) return reject(resp, 401, "token required");
    if (req->body.size() > 65536) return reject(resp, 413, "request too large");
    std::string body = req->body;
    ClientApp* app = ctx->app;
    std::string out = app->webCall([app, op, body]() {
        return app->webCommand(op, body);
    });
    if (out.empty()) return reject(resp, 503, "client busy");
    return sendJson(resp, 200, out);
}

} // namespace

int clientWebStart(ClientApp* app, const std::string& listen, const std::string& token,
                   std::string& err) {
    if (g_server) return 0;
    std::string host;
    int port = 0;
    if (!rtweb::parseListen(listen, 8081, host, port, err)) return -1;
    if (!rtweb::loopbackHost(host) && token.empty()) {
        err = "非回环监听必须同时设置 --web-token";
        return -1;
    }

    auto* service = new HttpService;
    auto ctx = std::make_shared<WebCtx>(WebCtx{app, token});
    service->GET("/", [ctx](HttpRequest* req, HttpResponse* resp) {
        if (!sameOrigin(req)) return reject(resp, 403, "origin not allowed");
        // 页面本身不做令牌校验：令牌由页面从 URL 取到后放进请求头，
        // 这样直接用浏览器打开时能先加载界面再提示输入令牌。
        return servePage(req, resp);
    });
    service->GET("/api/v1/status", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleStatus(ctx.get(), req, resp);
    });
    service->GET("/api/v1/devices", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleDevices(ctx.get(), req, resp);
    });
    service->GET("/api/v1/device", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleDeviceDetail(ctx.get(), req, resp);
    });
    service->POST("/api/v1/devices", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleCommand(ctx.get(), req, resp, "devices");
    });
    service->POST("/api/v1/connection", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleCommand(ctx.get(), req, resp, "connection");
    });
    service->POST("/api/v1/socks", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleCommand(ctx.get(), req, resp, "socks");
    });
    service->POST("/api/v1/forward", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleCommand(ctx.get(), req, resp, "forward");
    });
    // 通道是统一视图：关闭时不再区分底层是端口/串口/SOCKS，由 action 决定
    service->POST("/api/v1/channel", [ctx](HttpRequest* req, HttpResponse* resp) {
        if (req->GetParam("action") != "close") return reject(resp, 400, "unsupported action");
        return handleCommand(ctx.get(), req, resp, "channel.close");
    });
    service->POST("/api/v1/tty", [ctx](HttpRequest* req, HttpResponse* resp) {
        std::string op = req->GetParam("action");
        return handleCommand(ctx.get(), req, resp, op == "close" ? "tty.close" : "tty.open");
    });
    service->POST("/api/v1/child", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handleCommand(ctx.get(), req, resp, "child.stop");
    });
    service->GET("/api/v1/health", [](HttpRequest*, HttpResponse* resp) {
        return sendJson(resp, 200, "{\"ok\":true}");
    });
    service->GET("/favicon.ico", [](HttpRequest*, HttpResponse*) { return 204; });

    auto* server = new HttpServer(service);
    server->setHost(host.c_str());
    server->setPort(port);
    server->setThreadNum(2);
    if (http_server_run(server, 0) != 0) {
        err = "监听 " + host + ":" + std::to_string(port) + " 失败（端口被占用或地址不可用）";
        delete server;
        delete service;
        return -1;
    }
    g_server = server;
    g_service = service;
    return 0;
}

void clientWebStop() {
    if (!g_server) return;
    http_server_stop(g_server);
    delete g_server;
    delete g_service;
    g_server = nullptr;
    g_service = nullptr;
}

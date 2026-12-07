// rtunnel-client 本地控制台。
//
// HTTP 线程只做参数校验和 JSON 收发；所有对会话/监听/串口的读写都通过
// ClientApp::webCall 投递到 client 自己的事件循环，避免与隧道帧处理并发。
#include "client_web.hpp"
#include "client_app.hpp"
#include "client_web_html.hpp"
#include "common/gzip_util.hpp"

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

struct WebAsset {
    WebAsset(const unsigned char* d, unsigned int n, bool g) : data(d), len(n), gzip(g) {}
    const unsigned char* data;
    unsigned int         len;
    bool                 gzip;
    std::mutex           mu;
    bool                 plain_ready = false;
    std::string          plain;
};

WebAsset g_page{kClientWebBlob, kClientWebBlobLen, kClientWebBlobGzip};

bool loopbackHost(const std::string& host) {
    return host == "127.0.0.1" || host == "localhost" || host == "::1" || host == "::ffff:127.0.0.1";
}

// "8081" / "127.0.0.1:8081" / ":8081" / "[::1]:8081" / "0.0.0.0:8081"
bool parseListen(const std::string& spec, std::string& host, int& port, std::string& err) {
    std::string s = spec.empty() ? "127.0.0.1:8081" : spec;
    std::string pstr;
    bool had_host = false;
    if (s[0] == '[') {
        size_t close = s.find(']');
        if (close == std::string::npos) {
            err = "监听地址缺少 ']': " + s;
            return false;
        }
        host = s.substr(1, close - 1);
        had_host = true;
        if (close + 1 < s.size()) {
            if (s[close + 1] != ':') {
                err = "监听地址格式应为 [ADDR]:PORT: " + s;
                return false;
            }
            pstr = s.substr(close + 2);
        }
    }
    else {
        size_t pos = s.rfind(':');
        if (pos == std::string::npos) {
            pstr = s;
        }
        else {
            host = s.substr(0, pos);
            had_host = true;
            pstr = s.substr(pos + 1);
        }
    }
    if (!had_host)
        host = "127.0.0.1";
    else if (host.empty())
        host = "0.0.0.0";

    char* end = nullptr;
    long p = pstr.empty() ? 0 : strtol(pstr.c_str(), &end, 10);
    if (pstr.empty() || end == nullptr || *end != '\0' || p <= 0 || p > 65535) {
        err = "端口无效: " + pstr;
        return false;
    }
    port = (int)p;
    return true;
}

bool acceptsGzip(HttpRequest* req) {
    std::string ae = req->GetHeader("Accept-Encoding");
    for (auto& c : ae) c = (char)tolower((unsigned char)c);
    return ae.find("gzip") != std::string::npos;
}

int servePage(HttpRequest* req, HttpResponse* resp) {
    resp->content_type = TEXT_HTML;
    resp->SetHeader("Cache-Control", "no-cache");
    resp->SetHeader("X-Content-Type-Options", "nosniff");
    if (g_page.len == 0) {
        resp->status_code = HTTP_STATUS_NOT_FOUND;
        resp->body = "client web asset missing";
        return HTTP_STATUS_NOT_FOUND;
    }
    if (!g_page.gzip || acceptsGzip(req)) {
        if (g_page.gzip) resp->SetHeader("Content-Encoding", "gzip");
        resp->body.assign((const char*)g_page.data, g_page.len);
        return 200;
    }
    std::lock_guard<std::mutex> lk(g_page.mu);
    if (!g_page.plain_ready) {
        gzipDecompress((const char*)g_page.data, g_page.len, g_page.plain);
        g_page.plain_ready = true;
    }
    resp->body = g_page.plain;
    return 200;
}

// 浏览器发起的跨站写请求：Origin 必须与 Host 完全一致。
// 没有 Origin 的请求（curl、脚本）不做限制，只受回环/令牌约束。
bool sameOrigin(HttpRequest* req) {
    std::string origin = req->GetHeader("Origin");
    if (origin.empty()) return true;
    size_t p = origin.find("://");
    std::string hostport = p == std::string::npos ? origin : origin.substr(p + 3);
    return hostport == req->GetHeader("Host");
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
    if (!parseListen(listen, host, port, err)) return -1;
    if (!loopbackHost(host) && token.empty()) {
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

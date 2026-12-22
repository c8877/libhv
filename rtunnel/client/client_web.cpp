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
#include "plugin/plugin_host.hpp"
#include "plugin/plugin_json.hpp"
#include "cpputil/json.hpp"
#include "util/base64.h"

#include "HttpServer.h"
#include "HttpService.h"

#include <cctype>
#include <cstdio>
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

// ---------------------------------------------------------------- 插件管理 API
// 与 relay 管理面插件接口形状一致，前端共用渲染组件。本地控制台没有权限系统，
// 访问控制由同源校验 + 启动时的 --web-token 承担。

bool guardWeb(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!sameOrigin(req)) { reject(resp, 403, "origin not allowed"); return false; }
    if (!authorized(ctx, req)) { reject(resp, 401, "token required"); return false; }
    return true;
}

int sendObj(HttpResponse* resp, int code, const nlohmann::json& j) {
    return sendJson(resp, code, j.dump());
}

int pluginFail(HttpResponse* resp, int code, const std::string& error) {
    if (code == 404) {
        nlohmann::json j;
        j["ok"] = false;
        j["error"] = error;
        return sendObj(resp, code, j);
    }
    nlohmann::json j;
    j["ok"] = false;
    j["error"] = error;
    return sendObj(resp, code, j);
}

int handlePluginList(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!guardWeb(ctx, req, resp)) return resp->status_code;
    nlohmann::json items = nlohmann::json::array();
    for (auto& i : rtplug::list()) items.push_back(rtplug::infoJson(i, "client", true));
    nlohmann::json out;
    out["items"] = items;
    return sendObj(resp, 200, out);
}

int handlePluginSchema(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!guardWeb(ctx, req, resp)) return resp->status_code;
    std::string id = req->GetParam("id");
    rtplug::PluginInfo info;
    if (!rtplug::get(id, info)) return pluginFail(resp, 404, "插件不存在");
    nlohmann::json ui = nlohmann::json::parse(info.ui_json, nullptr, false);
    if (ui.is_discarded() || !ui.is_object()) ui = nlohmann::json::object();
    nlohmann::json out;
    out["id"] = id;
    out["schema_version"] = info.ui_schema;
    out["schema"] = ui;
    return sendObj(resp, 200, out);
}

int handlePluginDoc(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!guardWeb(ctx, req, resp)) return resp->status_code;
    std::string id = req->GetParam("id");
    rtplug::PluginInfo info;
    if (!rtplug::get(id, info)) return pluginFail(resp, 404, "插件不存在");
    nlohmann::json out;
    out["id"] = id;
    out["version"] = info.active_version;
    out["doc"] = rtplug::doc(id);
    return sendObj(resp, 200, out);
}

int handlePluginCall(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!guardWeb(ctx, req, resp)) return resp->status_code;
    if (req->body.size() > 1024 * 1024) return reject(resp, 413, "request too large");
    std::string id = req->GetParam("id");
    if (!rtplug::validId(id)) return pluginFail(resp, 400, "插件 id 不合法");
    nlohmann::json body = nlohmann::json::parse(req->body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return pluginFail(resp, 400, "请求体不是 JSON 对象");
    std::string op = body.contains("op") && body["op"].is_string() ? body["op"].get<std::string>() : std::string();
    if (op.empty()) return pluginFail(resp, 400, "缺少 op");
    rtplug::OpInfo oi;
    if (!rtplug::opInfo(id, op, oi)) return pluginFail(resp, 400, "插件未声明该操作: " + op);
    nlohmann::json p = body.contains("params") && body["params"].is_object()
                           ? body["params"]
                           : nlohmann::json::object();
    bool timed_out = false;
    rtplug::CallResult r = rtplug::call(id, op, p.dump(), oi.timeout_ms, &timed_out);
    if (timed_out) {
        nlohmann::json j;
        j["ok"] = false;
        j["error"] = "插件调用超时（" + op + "）";
        return sendObj(resp, 200, j);
    }
    nlohmann::json out = nlohmann::json::parse(r.body, nullptr, false);
    if (!out.is_object()) {
        nlohmann::json j;
        j["ok"] = false;
        j["error"] = "插件返回了非法 JSON";
        return sendObj(resp, 200, j);
    }
    return sendObj(resp, 200, out);
}

bool readLocalFile(const std::string& path, std::string& out, size_t max_size, std::string& err) {
    FILE* fp = fopen(path.c_str(), "rb");
    if (!fp) { err = "打不开文件: " + path; return false; }
    char buf[65536];
    size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        out.append(buf, n);
        if (out.size() > max_size) { fclose(fp); err = "文件过大"; return false; }
    }
    bool bad = ferror(fp) != 0;
    fclose(fp);
    if (bad) { err = "读取文件失败"; return false; }
    return true;
}

int handlePluginInstall(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!guardWeb(ctx, req, resp)) return resp->status_code;
    if (req->body.size() > 96 * 1024 * 1024) return reject(resp, 413, "request too large");
    nlohmann::json body = nlohmann::json::parse(req->body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return pluginFail(resp, 400, "请求体不是 JSON 对象");
    std::string path = body.contains("path") && body["path"].is_string() ? body["path"].get<std::string>() : std::string();
    std::string name = body.contains("name") && body["name"].is_string() ? body["name"].get<std::string>() : std::string();
    std::string data;
    std::string err;
    if (!path.empty()) {
        if (!readLocalFile(path, data, 64 * 1024 * 1024, err)) return pluginFail(resp, 400, err);
        if (name.empty()) {
            size_t k = path.find_last_of('/');
            name = k == std::string::npos ? path : path.substr(k + 1);
        }
    } else if (body.contains("data") && body["data"].is_string()) {
        const std::string& b64 = body["data"].get_ref<const std::string&>();
        data = hv::Base64Decode(b64.c_str(), (unsigned)b64.size());
        if (data.empty()) return pluginFail(resp, 400, "插件包数据为空");
        if (name.empty()) name = "plugin.bin";
    } else {
        return pluginFail(resp, 400, "需要 path（本机路径）或 data（base64 插件包）");
    }
    std::string out_id, out_ver;
    bool ok = rtplug::install(name, data, err, &out_id, &out_ver);
    if (!ok && out_id.empty()) return pluginFail(resp, 400, err.empty() ? "安装失败" : err);
    nlohmann::json out;
    out["ok"] = ok;
    if (!ok) out["error"] = err;
    nlohmann::json dj;
    dj["id"] = out_id;
    dj["version"] = out_ver;
    dj["active_version"] = out_ver;
    if (!ok) dj["error"] = err;
    out["data"] = dj;
    return sendObj(resp, 200, out);
}

int handlePluginAction(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!guardWeb(ctx, req, resp)) return resp->status_code;
    if (req->body.size() > 1024 * 1024) return reject(resp, 413, "request too large");
    std::string id = req->GetParam("id");
    if (!rtplug::validId(id)) return pluginFail(resp, 400, "插件 id 不合法");
    nlohmann::json body = nlohmann::json::parse(req->body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return pluginFail(resp, 400, "请求体不是 JSON 对象");
    std::string action = body.contains("action") && body["action"].is_string() ? body["action"].get<std::string>() : std::string();
    std::string version = body.contains("version") && body["version"].is_string() ? body["version"].get<std::string>() : std::string();
    std::string err;
    bool ok = false;
    if (action == "load" || action == "enable") {
        ok = rtplug::enable(id, err);
    } else if (action == "unload" || action == "disable") {
        ok = rtplug::unload(id, err);
    } else if (action == "reload") {
        ok = rtplug::reload(id, err);
    } else if (action == "remove" || action == "delete") {
        ok = rtplug::remove(id, err);
    } else if (action == "delete_version") {
        if (version.empty()) return pluginFail(resp, 400, "delete_version 需要指定版本");
        ok = rtplug::removeVersion(id, version, err);
    } else if (action == "activate" || action == "rollback") {
        ok = rtplug::activate(id, version, err);
    } else {
        return pluginFail(resp, 400, "不支持的动作: " + action);
    }
    if (!ok) return pluginFail(resp, 400, err.empty() ? "操作失败" : err);
    rtplug::PluginInfo info;
    nlohmann::json out;
    out["ok"] = true;
    if (rtplug::get(id, info)) {
        out["data"] = rtplug::infoJson(info, "client", true);
    } else {
        nlohmann::json dj;
        dj["id"] = id;
        dj["removed"] = true;
        out["data"] = dj;
    }
    return sendObj(resp, 200, out);
}

int handlePluginRescan(const WebCtx* ctx, HttpRequest* req, HttpResponse* resp) {
    if (!guardWeb(ctx, req, resp)) return resp->status_code;
    rtplug::rescan();
    nlohmann::json items = nlohmann::json::array();
    for (auto& i : rtplug::list()) items.push_back(rtplug::infoJson(i, "client", true));
    nlohmann::json out;
    out["ok"] = true;
    out["items"] = items;
    return sendObj(resp, 200, out);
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
    // 插件管理：展示/调用本机插件、上传或指定路径安装、生命周期动作与重新扫描
    service->GET("/api/v1/plugins", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handlePluginList(ctx.get(), req, resp);
    });
    service->GET("/api/v1/plugins/:id/schema", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handlePluginSchema(ctx.get(), req, resp);
    });
    service->GET("/api/v1/plugins/:id/doc", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handlePluginDoc(ctx.get(), req, resp);
    });
    service->POST("/api/v1/plugins/:id/call", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handlePluginCall(ctx.get(), req, resp);
    });
    service->POST("/api/v1/plugins/install", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handlePluginInstall(ctx.get(), req, resp);
    });
    service->POST("/api/v1/plugins/rescan", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handlePluginRescan(ctx.get(), req, resp);
    });
    service->POST("/api/v1/plugins/:id/action", [ctx](HttpRequest* req, HttpResponse* resp) {
        return handlePluginAction(ctx.get(), req, resp);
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

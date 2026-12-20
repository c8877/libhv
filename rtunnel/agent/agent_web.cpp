#include "agent_web.hpp"
#include "common/logging.hpp"
#include "cpputil/hstring.h"
#include "agent_app.hpp"
#include "agent_web_html.hpp"
#include "cm_editor_js.hpp"
#include "common/gzip_util.hpp"
#include "common/http_encoding.hpp"
#include "common/local_web.hpp"
#include "fs_session.hpp"
#include "fs_ui_js.hpp"
#include "file_view_js.hpp"
#include "sysop_service.hpp"
#include "agent_plugin_api.hpp"
#include "table_ui_js.hpp"

#include "HttpServer.h"
#include "hasync.h"
#include "HttpService.h"
#include "WebSocketServer.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>

using namespace hv;

namespace {

HttpService* g_service = nullptr;
HttpServer* g_server = nullptr;
WebSocketService* g_ws = nullptr;

struct LocalFsConn;

class LocalSink : public rtfs::Sink {
public:
    explicit LocalSink(LocalFsConn* c) : conn_(c) {}
    void send(bool binary, const std::string& msg) override;

private:
    LocalFsConn* conn_;
};

struct LocalFsConn {
    WebSocketChannelPtr ws;
    std::unique_ptr<LocalSink> sink;
    std::unique_ptr<rtfs::Session> session;
};

std::mutex g_fs_mu;
std::map<WebSocketChannel*, std::shared_ptr<LocalFsConn>> g_fs_conns;

void LocalSink::send(bool binary, const std::string& msg) {
    if (conn_ && conn_->ws && conn_->ws->isConnected()) {
        conn_->ws->send(msg, binary ? WS_OPCODE_BINARY : WS_OPCODE_TEXT);
    }
}

void setNoCacheHeaders(HttpResponse* resp) {
    resp->SetHeader("Cache-Control", "no-store");
    resp->SetHeader("X-Content-Type-Options", "nosniff");
    resp->SetHeader("Vary", "Accept-Encoding");
}

// 浏览器 WS 会带 Origin；只允许与当前 Host 同源，避免跨站劫持。
// 异步 JSON API 的统一响应：no-store + 可选 gzip。
// 处理函数跑在 hv::async 线程池，进程双采样/IPC 采集阻塞不会卡住 HTTP 与 WebSocket。
void sendJson(HttpRequest* req, const HttpResponseWriterPtr& writer, const std::string& body) {
    writer->Begin();
    writer->WriteHeader("Cache-Control", "no-store");
    writer->WriteHeader("X-Content-Type-Options", "nosniff");
    writer->WriteHeader("Vary", "Accept-Encoding");
    writer->WriteHeader("Content-Type", "application/json");
    if (body.size() > 2048 && hvAcceptsEncoding(req->GetHeader("Accept-Encoding"), "gzip")) {
        std::string gz;
        if (gzipCompress(body, gz, 6)) {
            writer->WriteHeader("Content-Encoding", "gzip");
            writer->End(gz);
            return;
        }
    }
    writer->End(body);
}

// 内嵌前端资源：构建时已 gzip，浏览器直接拿压缩体；
// 非 gzip 客户端首次访问时解压一份缓存，之后复用。
using rtweb::WebAsset;
using rtweb::serveAsset;

WebAsset g_html(kAgentWebBlob, kAgentWebBlobLen, kAgentWebBlobGzip);
WebAsset g_fs(kFsUiBlob, kFsUiBlobLen, kFsUiBlobGzip);
WebAsset g_table(kTableUiBlob, kTableUiBlobLen, kTableUiBlobGzip);
WebAsset g_editor(kCmEditorBlob, kCmEditorBlobLen, kCmEditorBlobGzip);

bool sameOrigin(HttpRequest* req) {
    return rtweb::originMatchesHost(req->GetHeader("Origin"), req->GetHeader("Host"));
}

// 本地页写操作令牌：从 X-Rtunnel-Token 头、?token= 参数或 cookie 取，
// 使用定长比较避免时序侧信道。令牌自动生成并落盘 0600，不随页面 HTML 下发。
std::string webTokenOf(HttpRequest* req) {
    std::string got = req->GetHeader("X-Rtunnel-Token");
    if (got.empty()) got = req->GetParam("token");
    if (got.empty()) {
        std::string cookie = req->GetHeader("Cookie");
        const std::string key = "rt_web_token=";
        size_t pos = cookie.find(key);
        if (pos != std::string::npos) {
            size_t b = pos + key.size();
            size_t e = cookie.find(';', b);
            got = cookie.substr(b, e == std::string::npos ? std::string::npos : e - b);
        }
    }
    return got;
}

bool webAuthorized(HttpRequest* req, const std::string& token) {
    if (token.empty()) return false;
    std::string got = webTokenOf(req);
    if (got.size() != token.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < got.size(); ++i) diff |= (unsigned char)(got[i] ^ token[i]);
    return diff == 0;
}

} // namespace

int agentWebStart(AgentApp* app, const std::string& listen, std::string& err) {
    if (g_server) return 0;
    std::string host;
    int port = 0;
    if (!rtweb::parseListen(listen, 8080, host, port, err)) return -1;
    if (!rtweb::loopbackHost(host) && app->web_token.empty()) {
        err = "非回环监听必须配置本地页令牌（--web-token 或自动生成的 token 文件）";
        return -1;
    }
    if (!rtweb::loopbackHost(host)) {
        logf_w_("[agent] local web on %s:%d：写操作需要令牌（见 %s）",
                host.c_str(), port, "rtunnel-agent.web-token");
    }

    // 异步 handler 跑在 hv::async 线程池。默认 min=1 会常驻一个线程、
    // max=CPU 核数会让多标签页各占一个；这里按需创建、上限 4、空闲 15s 退出。
    hv::async::startup(0, 4, 15000);
    // 静态资源在构建时已压成 gzip，这里只按 Accept-Encoding 决定发压缩体还是解压后的正文
    auto* service = new HttpService;
    auto serveJsAsset = [](WebAsset& asset) {
        return [&asset](HttpRequest* req, HttpResponse* resp) {
            return serveAsset(req, resp, asset, APPLICATION_JAVASCRIPT);
        };
    };
    service->GET("/assets/cm-editor.js", serveJsAsset(g_editor));
    service->GET("/assets/fs-ui.js", serveJsAsset(g_fs));
    service->GET("/assets/table-ui.js", serveJsAsset(g_table));
    service->GET("/", [app](HttpRequest* req, HttpResponse* resp) {
        // 页面一打开就预热进程/服务缓存，切到对应 tab 时不用等 systemctl
        app->requestWarm(90000);
        app->noteWebRequest();
        resp->SetHeader("X-Content-Type-Options", "nosniff");
        // 带正确 ?token= 打开页面时种一个同源 HttpOnly Cookie，后续 WebSocket 也能带上
        if (!app->web_token.empty() && webAuthorized(req, app->web_token)) {
            resp->SetHeader("Set-Cookie",
                            "rt_web_token=" + app->web_token + "; Path=/; HttpOnly; SameSite=Strict");
        }
        return serveAsset(req, resp, g_html, TEXT_HTML);
    });
    service->GET("/api/v1/sysinfo", [app](HttpRequest* req, HttpResponse* resp) {
        // 页面打开期间靠 2s 轮询续期，关闭后 90s 内自然停止；
        // noteWebRequest 让暂停在 10s 的空闲快照立即补齐
        app->requestWarm(90000);
        app->noteWebRequest();
        setNoCacheHeaders(resp);
        resp->content_type = APPLICATION_JSON;
        std::string body = app->webSnapshot();
        if (hvAcceptsEncoding(req->GetHeader("Accept-Encoding"), "gzip")) {
            std::string gz;
            if (gzipCompress(body, gz, 6)) {
                resp->SetHeader("Content-Encoding", "gzip");
                resp->body.swap(gz);
                return 200;
            }
        }
        resp->body.swap(body);
        return 200;
    });
    service->GET("/api/v1/procs", [app](const HttpRequestPtr& req, const HttpResponseWriterPtr& writer) {
        nlohmann::json q;
        q["sort"] = req->GetParam("sort", "cpu");
        q["dir"] = atoi(req->GetParam("dir", "0").c_str());
        q["q"] = req->GetParam("q");
        q["kernel"] = req->GetParam("kernel", "0") == "1";
        q["page"] = atoi(req->GetParam("page", "1").c_str());
        q["page_size"] = atoi(req->GetParam("page_size", "10").c_str());
        q["refresh"] = req->GetParam("refresh", "0") == "1";
        std::string body = app->querySync([app, q]() { return app->procsListJson(q); });
        if (body.empty()) body = "{\"op\":\"list\",\"error\":\"busy\"}";
        sendJson(req.get(), writer, body);
    });
    // 进程信号：本地页与管理台走同一条路（helper 校验 pid/信号），
    // 不是本地直接 kill —— agent 是 rtunnel 身份，杀不了别人的进程。
    service->POST("/api/v1/procs/signal", [app](const HttpRequestPtr& req, const HttpResponseWriterPtr& writer) {
        if (!sameOrigin(req.get())) {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"origin not allowed\"}");
            return;
        }
        if (!webAuthorized(req.get(), app->web_token)) {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"本地写操作需要令牌（?token=...）\"}");
            return;
        }
        nlohmann::json j = nlohmann::json::parse(req->body, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"参数格式错误\"}");
            return;
        }
        nlohmann::json p;
        p["pid"] = j.value("pid", 0);
        p["signal"] = j.value("signal", 15);
        std::string body = app->querySync([p]() { return rtsysop::run("proc_signal", p).dump(); });
        if (body.empty()) body = "{\"ok\":false,\"error\":\"busy\"}";
        sendJson(req.get(), writer, body);
    });
    service->GET("/api/v1/net", [app](const HttpRequestPtr& req, const HttpResponseWriterPtr& writer) {
        nlohmann::json q;
        q["scope"] = req->GetParam("scope", "all");
        q["proc"] = req->GetParam("proc", "1") != "0";
        q["page"] = atoi(req->GetParam("page", "1").c_str());
        q["page_size"] = atoi(req->GetParam("page_size", "10").c_str());
        q["q"] = req->GetParam("q");
        q["sort"] = req->GetParam("sort");
        q["dir"] = atoi(req->GetParam("dir", "0").c_str());
        q["listen"] = req->GetParam("listen", "0") == "1";
        q["utype"] = req->GetParam("utype", "all");
        q["ipc_kind"] = req->GetParam("ipc_kind", "shm");
        q["refresh"] = req->GetParam("refresh", "0") == "1";
        std::string body = app->querySync([app, q]() { return app->netSnapshotJson(q); });
        if (body.empty())
            body = "{\"error\":\"busy\",\"scope\":\"" + q["scope"].get<std::string>() +
                   "\",\"summary\":{\"tcp\":-1,\"udp\":-1,\"unix\":-1,\"ipc\":-1}}";
        sendJson(req.get(), writer, body);
    });
    service->GET("/api/v1/plugin", [app](const HttpRequestPtr& req, const HttpResponseWriterPtr& writer) {
        std::string op = req->GetParam("op");
        if (!rtplugapi::isPluginOp(op)) {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"unsupported op\"}");
            return;
        }
        // 本地页没有账号体系：服务控制、进程信号、电源、口令校验只走管理台
        // （那里按设备权限校验，例如 device.plugin.write / device.power），
        // 不在这个无鉴权的本机接口上暴露。
        if (op == "svc_action" || op == "svc_logs" || op == "proc_signal" ||
            op == "power" || op == "check_password") {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"该操作只能在管理台执行\"}");
            return;
        }
        // 写操作必须来自本站页面：跨站 fetch 带不了自定义头（会先触发 preflight 被拒），
        // 这样也挡住用顶层导航（<img>/<a>）触发 GET 的 CSRF。
        if (op == "plugin_call_write" &&
            (!sameOrigin(req.get()) || req->GetHeader("X-Requested-With").empty())) {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"该操作只能从设备本地页发起\"}");
            return;
        }
        if (op == "plugin_call_write" && !webAuthorized(req.get(), app->web_token)) {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"本地写操作需要令牌（?token=...）\"}");
            return;
        }
        nlohmann::json p = nlohmann::json::parse(req->GetParam("params"), nullptr, false);
        if (p.is_discarded() || !p.is_object()) p = nlohmann::json::object();
        // 采样配置在本地页只读：管理台按 device.metrics.write 校验，本地无账号体系
        if (op == "plugin_call_write" && p.value("id", std::string()) == "sysinfo-metrics") {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"本地页只读，采样配置请在管理台修改\"}");
            return;
        }
        std::vector<std::string> roots;
        roots.push_back(app->file_dir);
        roots.push_back("/tmp");
        std::string pubkey = app->plugin_pubkey;
        std::string body = app->querySync([op, p, roots, pubkey]() {
            std::string s = rtplugapi::handle(op, p, roots, true, pubkey).dump();
            if (s.size() > 30000) s = "{\"ok\":false,\"error\":\"结果过大，请缩小查询范围\"}";
            return s;
        });
        if (body.empty()) body = "{\"ok\":false,\"error\":\"busy\"}";
        sendJson(req.get(), writer, body);
    });
    service->GET("/api/v1/health", [](HttpRequest*, HttpResponse* resp) {
        resp->content_type = APPLICATION_JSON;
        resp->SetHeader("Cache-Control", "no-store");
        resp->body = "{\"ok\":true}";
        return 200;
    });
    service->GET("/favicon.ico", [](HttpRequest*, HttpResponse*) { return 204; });

    auto* ws = new WebSocketService;
    ws->onopen = [app](const WebSocketChannelPtr& ch, const HttpRequestPtr& req) {
        if (!sameOrigin(req.get())) {
            ch->close();
            return;
        }
        std::string wpath = req->Path();
        if (wpath == "/ws/fs" || wpath.compare(0, 7, "/ws/fs/") == 0) {
            if (!app->fsReady()) {
                ch->close();
                return;
            }
            if (!webAuthorized(req.get(), app->web_token)) {
                ch->close();
                return;
            }
            auto conn = std::make_shared<LocalFsConn>();
            conn->ws = ch;
            conn->sink.reset(new LocalSink(conn.get()));
            conn->session.reset(new rtfs::Session(&app->fsService(), conn->sink.get(), app->devid, false, true));
            conn->session->setUnlimited(true);
            std::lock_guard<std::mutex> lk(g_fs_mu);
            g_fs_conns[ch.get()] = conn;
            return;
        }
        ch->close();
    };
    ws->onmessage = [](const WebSocketChannelPtr& ch, const std::string& msg) {
        {
            std::shared_ptr<LocalFsConn> conn;
            {
                std::lock_guard<std::mutex> lk(g_fs_mu);
                auto it = g_fs_conns.find(ch.get());
                if (it != g_fs_conns.end()) conn = it->second;
            }
            if (conn) {
                if (!conn->session) return;
                if (ch->opcode == WS_OPCODE_BINARY)
                    conn->session->onBinary(msg);
                else
                    conn->session->onText(msg);
                return;
            }
        }
    };
    ws->onclose = [](const WebSocketChannelPtr& ch) {
        {
            std::shared_ptr<LocalFsConn> conn;
            {
                std::lock_guard<std::mutex> lk(g_fs_mu);
                auto it = g_fs_conns.find(ch.get());
                if (it != g_fs_conns.end()) {
                    conn = it->second;
                    g_fs_conns.erase(it);
                }
            }
            if (conn) {
                if (conn->session) conn->session->onClose();
                return;
            }
        }
    };

    auto* server = new HttpServer(service);
    server->ws = ws;
    server->setHost(host.c_str());
    server->setPort(port);
    server->setThreadNum(1);
    int rc = http_server_run(server, 0);
    if (rc != 0) {
        err = "监听 " + host + ":" + std::to_string(port) + " 失败（端口被占用或地址不可用）";
        delete server;
        delete service;
        delete ws;
        return -1;
    }
    g_server = server;
    g_service = service;
    g_ws = ws;
    return 0;
}

void agentWebStop() {
    if (!g_server) return;
    {
        std::lock_guard<std::mutex> lk(g_fs_mu);
        for (auto& kv : g_fs_conns) {
            if (kv.second->session) kv.second->session->onClose();
        }
        g_fs_conns.clear();
    }
    http_server_stop(g_server);
    delete g_server;
    delete g_service;
    delete g_ws;
    g_server = nullptr;
    g_service = nullptr;
    g_ws = nullptr;
}

#include "agent_web.hpp"
#include "common/logging.hpp"
#include "cpputil/hstring.h"
#include "agent_app.hpp"
#include "agent_web_html.hpp"
#include "cm_editor_js.hpp"
#include "common/gzip_util.hpp"
#include "fs_session.hpp"
#include "fs_ui_js.hpp"
#include "file_view_js.hpp"
#include "svc_session.hpp"
#include "storage_ui_js.hpp"
#include "svc_ui_js.hpp"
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

struct LocalSvcConn;

class LocalSvcSink : public rtvs::Sink {
public:
    explicit LocalSvcSink(LocalSvcConn* c) : conn_(c) {}
    void send(const std::string& msg) override;

private:
    LocalSvcConn* conn_;
};

struct LocalSvcConn {
    WebSocketChannelPtr ws;
    std::unique_ptr<LocalSvcSink> sink;
    std::unique_ptr<rtvs::Session> session;
};

std::mutex g_svc_mu;
std::map<WebSocketChannel*, std::shared_ptr<LocalSvcConn>> g_svc_conns;

void LocalSvcSink::send(const std::string& msg) {
    if (conn_ && conn_->ws && conn_->ws->isConnected()) {
        conn_->ws->send(msg, WS_OPCODE_TEXT);
    }
}

void LocalSink::send(bool binary, const std::string& msg) {
    if (conn_ && conn_->ws && conn_->ws->isConnected()) {
        conn_->ws->send(msg, binary ? WS_OPCODE_BINARY : WS_OPCODE_TEXT);
    }
}

// "8080" / "127.0.0.1:8080" / ":8080" / "0.0.0.0:8080" / "[::1]:8080"
bool parseListen(const std::string& spec, std::string& host, int& port, std::string& err) {
    std::string s = spec.empty() ? "127.0.0.1:8080" : spec;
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

// Accept-Encoding: gzip / gzip;q=0.5 / br, gzip;q=0 / *
bool acceptsGzip(HttpRequest* req) {
    std::string ae = req->GetHeader("Accept-Encoding");
    size_t pos = 0;
    while (pos < ae.size()) {
        size_t comma = ae.find(',', pos);
        std::string item = ae.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        size_t b = item.find_first_not_of(" \t");
        size_t e = item.find_last_not_of(" \t");
        if (b == std::string::npos) {
            if (comma == std::string::npos) break;
            pos = comma + 1;
            continue;
        }
        item = item.substr(b, e - b + 1);
        size_t semi = item.find(';');
        std::string token = item.substr(0, semi);
        hv::tolower(token);
        if (token == "gzip" || token == "*") {
            if (semi != std::string::npos) {
                size_t q = item.find("q=", semi);
                if (q != std::string::npos && atof(item.c_str() + q + 2) <= 0) return false;
            }
            return true;
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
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
    if (body.size() > 2048 && acceptsGzip(req)) {
        std::string gz;
        if (gzipCompress(body, gz, 6)) {
            writer->WriteHeader("Content-Encoding", "gzip");
            writer->End(gz);
            return;
        }
    }
    writer->End(body);
}

bool sameOrigin(HttpRequest* req) {
    std::string origin = req->GetHeader("Origin");
    if (origin.empty()) return true;
    std::string host = req->GetHeader("Host");
    if (host.empty()) return false;
    size_t p = origin.find("://");
    std::string rest = p == std::string::npos ? origin : origin.substr(p + 3);
    size_t slash = rest.find('/');
    if (slash != std::string::npos) rest = rest.substr(0, slash);
    return rest == host;
}

// 内嵌前端资源：构建时已 gzip，浏览器直接拿压缩体；
// 非 gzip 客户端首次访问时解压一份缓存，之后复用。
struct WebAsset {
    WebAsset(const unsigned char* b, unsigned int n, bool g) : blob(b), len(n), gzip(g) {}
    const unsigned char* blob;
    unsigned int len;
    bool gzip;
    std::mutex mu;
    std::string plain;
    bool plain_ready = false;
    std::string etag_gz;   // 压缩体/正文各一个 ETag：同一个 URL 有两种表示
    std::string etag_raw;
};

WebAsset g_html(kAgentWebBlob, kAgentWebBlobLen, kAgentWebBlobGzip);
WebAsset g_fs(kFsUiBlob, kFsUiBlobLen, kFsUiBlobGzip);
WebAsset g_svc(kSvcUiBlob, kSvcUiBlobLen, kSvcUiBlobGzip);
WebAsset g_table(kTableUiBlob, kTableUiBlobLen, kTableUiBlobGzip);
WebAsset g_fileView(kFileViewBlob, kFileViewBlobLen, kFileViewBlobGzip);
WebAsset g_storage(kStorageUiBlob, kStorageUiBlobLen, kStorageUiBlobGzip);
WebAsset g_editor(kCmEditorBlob, kCmEditorBlobLen, kCmEditorBlobGzip);

// 资源 ETag：内容只随 agent 版本变，用 FNV-1a 算一次存下来。
// 本地页是 1.2 MB 的单文件，之前发 no-store，每次打开都重新拉 380 KB gzip。
std::string assetEtag(WebAsset& a, bool compressed) {
    std::string& slot = compressed ? a.etag_gz : a.etag_raw;
    if (!slot.empty()) return slot;
    uint64_t h = 1469598103934665603ULL;
    for (unsigned int i = 0; i < a.len; ++i) {
        h ^= a.blob[i];
        h *= 1099511628211ULL;
    }
    char buf[48];
    snprintf(buf, sizeof buf, "\"%x-%08x%s\"", (unsigned)a.len, (unsigned)(h ^ (h >> 32)),
             compressed ? "-g" : "-p");
    slot = buf;
    return slot;
}

int serveAsset(HttpRequest* req, HttpResponse* resp, WebAsset& a, http_content_type type) {
    bool compressed = a.gzip && acceptsGzip(req);
    std::string etag = assetEtag(a, compressed);
    resp->content_type = type;
    resp->SetHeader("ETag", etag);
    resp->SetHeader("Cache-Control", "no-cache");   // 每次复验；内容没变回 304 不带正文
    resp->SetHeader("Vary", "Accept-Encoding");
    if (req->GetHeader("If-None-Match") == etag) {
        resp->status_code = HTTP_STATUS_NOT_MODIFIED;
        return (int)HTTP_STATUS_NOT_MODIFIED;
    }
    if (compressed) {
        resp->SetHeader("Content-Encoding", "gzip");
        resp->body.assign((const char*)a.blob, a.len);
        return 200;
    }
    if (!a.gzip) {
        resp->body.assign((const char*)a.blob, a.len);
        return 200;
    }
    std::lock_guard<std::mutex> lk(a.mu);
    if (!a.plain_ready) a.plain_ready = gzipDecompress((const char*)a.blob, a.len, a.plain);
    resp->body = a.plain;
    return 200;
}

} // namespace

int agentWebStart(AgentApp* app, const std::string& listen, std::string& err) {
    if (g_server) return 0;
    std::string host;
    int port = 0;
    if (!parseListen(listen, host, port, err)) return -1;
    if (host != "127.0.0.1" && host != "localhost" && host != "::1") {
        logf_w_("[agent] local web on %s:%d; file/service WebSocket access control is "
                "same-origin only unless --file-token/--svc-token is configured",
                host.c_str(), port);
    }

    // 异步 handler 跑在 hv::async 线程池。默认 min=1 会常驻一个线程、
    // max=CPU 核数会让多标签页各占一个；这里按需创建、上限 4、空闲 15s 退出。
    hv::async::startup(0, 4, 15000);
    // 静态资源在构建时已压成 gzip，这里只按 Accept-Encoding 决定发压缩体还是解压后的正文
    auto* service = new HttpService;
    auto serveJsAsset = [](WebAsset& asset) {
        return [&asset](HttpRequest* req, HttpResponse* resp) {
            resp->SetHeader("X-Content-Type-Options", "nosniff");
            return serveAsset(req, resp, asset, APPLICATION_JAVASCRIPT);
        };
    };
    service->GET("/assets/cm-editor.js", serveJsAsset(g_editor));
    service->GET("/assets/fs-ui.js", serveJsAsset(g_fs));
    service->GET("/assets/svc-ui.js", serveJsAsset(g_svc));
    service->GET("/assets/table-ui.js", serveJsAsset(g_table));
    service->GET("/assets/file-view.js", serveJsAsset(g_fileView));
    service->GET("/assets/storage-ui.js", serveJsAsset(g_storage));
    service->GET("/", [app](HttpRequest* req, HttpResponse* resp) {
        // 页面一打开就预热进程/服务缓存，切到对应 tab 时不用等 systemctl
        app->requestWarm(90000);
        app->noteWebRequest();
        resp->SetHeader("X-Content-Type-Options", "nosniff");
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
        if (acceptsGzip(req)) {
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
    service->GET("/api/v1/storage/tree", [app](const HttpRequestPtr& req, const HttpResponseWriterPtr& writer) {
        nlohmann::json q;
        q["mount"] = req->GetParam("mount", "/");
        std::string path = req->GetParam("path");
        if (!path.empty()) q["path"] = path;
        int depth = atoi(req->GetParam("depth", "1").c_str());
        if (depth < 0) depth = 0;
        if (depth > 64) depth = 64;
        q["depth"] = depth;
        if (req->GetParam("force") == "1") q["force"] = true;
        std::string body = app->storageSync([app, q]() { return app->storageTreeJson(q); });
        if (body.empty()) body = "{\"ok\":false,\"error\":\"busy\"}";
        sendJson(req.get(), writer, body);
    });
    service->GET("/api/v1/metrics", [app](const HttpRequestPtr& req, const HttpResponseWriterPtr& writer) {
        std::string series = req->GetParam("series");
        if (series.empty()) {
            sendJson(req.get(), writer, "{\"error\":\"series required\"}");
            return;
        }
        nlohmann::json q;
        q["series"] = series;
        q["since_ts"] = atoll(req->GetParam("since_ts", "0").c_str());
        sendJson(req.get(), writer, app->metricPointsJson(q));
    });
    // 设备运维只有插件一条路：旧的 sysop op 不再从这个无鉴权接口暴露
    service->GET("/api/v1/plugin", [app](const HttpRequestPtr& req, const HttpResponseWriterPtr& writer) {
        std::string op = req->GetParam("op");
        if (!rtplugapi::isPluginOp(op)) {
            sendJson(req.get(), writer, "{\"ok\":false,\"error\":\"unsupported op\"}");
            return;
        }
        // 本地页没有账号体系：服务控制、进程信号、电源、口令校验只走管理台
        // （那里有 device.svc / device.proc.signal / device.power 的权限判定），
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
        nlohmann::json p = nlohmann::json::parse(req->GetParam("params"), nullptr, false);
        if (p.is_discarded() || !p.is_object()) p = nlohmann::json::object();
        std::vector<std::string> roots;
        roots.push_back(app->file_dir);
        roots.push_back("/tmp");
        std::string body = app->querySync([op, p, roots]() {
            std::string s = rtplugapi::handle(op, p, roots, true).dump();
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
        if (req->path == "/ws/fs" || req->path.compare(0, 7, "/ws/fs/") == 0) {
            if (!app->fsReady()) {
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
        if (req->path == "/ws/svc" || req->path.compare(0, 8, "/ws/svc/") == 0) {
            if (!app->svcReady()) {
                ch->close();
                return;
            }
            // 直连 WS（例如深链直接打开服务页）时也保证缓存已在刷新
            app->requestWarm(90000);
            auto conn = std::make_shared<LocalSvcConn>();
            conn->ws = ch;
            conn->sink.reset(new LocalSvcSink(conn.get()));
            conn->session.reset(new rtvs::Session(&app->svcService(), conn->sink.get(), app->loop,
                                                  app->devid, false));
            std::lock_guard<std::mutex> lk(g_svc_mu);
            g_svc_conns[ch.get()] = conn;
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
        std::shared_ptr<LocalSvcConn> conn;
        {
            std::lock_guard<std::mutex> lk(g_svc_mu);
            auto it = g_svc_conns.find(ch.get());
            if (it == g_svc_conns.end()) return;
            conn = it->second;
        }
        if (conn->session) conn->session->onText(msg);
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
        std::shared_ptr<LocalSvcConn> conn;
        {
            std::lock_guard<std::mutex> lk(g_svc_mu);
            auto it = g_svc_conns.find(ch.get());
            if (it == g_svc_conns.end()) return;
            conn = it->second;
            g_svc_conns.erase(it);
        }
        if (conn->session) conn->session->onClose();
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
    {
        std::lock_guard<std::mutex> lk(g_svc_mu);
        for (auto& kv : g_svc_conns) {
            if (kv.second->session) kv.second->session->onClose();
        }
        g_svc_conns.clear();
    }
    http_server_stop(g_server);
    delete g_server;
    delete g_service;
    delete g_ws;
    g_server = nullptr;
    g_service = nullptr;
    g_ws = nullptr;
}

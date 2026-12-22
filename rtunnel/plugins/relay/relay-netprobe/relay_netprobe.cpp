// relay 示例插件 netprobe：从本进程发起 TCP/HTTP 连通性探测，只读、只依赖 libc 与 ABI 头。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"

#include "cpputil/json.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

using nlohmann::json;

namespace {

using Clock = std::chrono::steady_clock;

const char* kOps = R"JSON([
 {"name":"tcp_connect","title":"TCP 连通性","write":false,"timeout_ms":30000},
 {"name":"http_get","title":"HTTP GET","write":false,"timeout_ms":30000},
 {"name":"about","title":"说明","write":false}
])JSON";

const char* kUi = R"JSON({
 "schema_version": 4,
 "order": 110,
 "category": "网络",
 "title": "网络探测",
 "nav": [
  {
   "id": "probe",
   "label": "探测",
   "cards": [
    {
     "id": "about-card",
     "type": "kv",
     "title": "插件信息",
     "sub": "当前宿主与插件版本",
     "span": 2,
     "load": "about",
     "columns": 3,
     "no_refresh": false,
     "items": [
      {"label": "插件版本", "key": "plugin_version", "format": "mono"},
      {"label": "宿主类型", "key": "host_kind", "format": "mono"},
      {"label": "宿主版本", "key": "host_version", "format": "mono"}
     ]
    },
    {
     "id": "tcp-form",
     "type": "form",
     "title": "TCP 连通性",
     "sub": "向目标地址做一次 TCP 连接，返回是否可达与耗时",
     "span": 2,
     "fields": [
      {"key": "host", "label": "主机", "required": true, "placeholder": "如 192.168.1.133", "hint": "域名或 IP", "ai_skip": true},
      {"key": "port", "label": "端口", "type": "number", "min": 1, "max": 65535, "default": 22, "required": true, "ai_skip": true},
      {"key": "timeout_ms", "label": "超时（毫秒）", "type": "number", "min": 100, "max": 30000, "default": 3000, "ai_skip": true}
     ],
     "submit": "tcp_connect",
     "submit_text": "探测",
     "show_result": true,
     "result_title": "探测结果",
     "result_meta": [
      {"label": "主机", "key": "host"},
      {"label": "端口", "key": "port"},
      {"label": "可达", "key": "reachable"},
      {"label": "耗时（毫秒）", "key": "latency_ms"}
     ]
    },
    {
     "id": "http-form",
     "type": "form",
     "title": "HTTP GET",
     "sub": "发起一次 HTTP/1.1 GET，返回状态码、耗时与响应体摘要",
     "span": 2,
     "fields": [
      {"key": "url", "label": "URL", "required": true, "placeholder": "http://192.168.1.133:8080/health", "hint": "仅支持 http://", "ai_skip": true},
      {"key": "timeout_ms", "label": "超时（毫秒）", "type": "number", "min": 100, "max": 30000, "default": 5000, "ai_skip": true},
      {"key": "max_bytes", "label": "响应体上限（字节）", "type": "number", "min": 0, "max": 65536, "default": 4096, "hint": "超过上限只保留前 max_bytes 字节", "ai_skip": true}
     ],
     "submit": "http_get",
     "submit_text": "请求",
     "show_result": true,
     "result_title": "响应摘要",
     "result_meta": [
      {"label": "状态码", "key": "status"},
      {"label": "耗时（毫秒）", "key": "latency_ms"},
      {"label": "字节", "key": "size"}
     ]
    }
   ]
  }
 ]
})JSON";

int asInt(const json& p, const char* key, int def) {
    auto it = p.find(key);
    if (it == p.end() || it->is_null()) return def;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number_unsigned()) return (int)it->get<unsigned long long>();
    if (it->is_number_float()) return (int)it->get<double>();
    if (it->is_string()) {
        const std::string& v = it->get_ref<const std::string&>();
        if (v.empty()) return def;
        char* end = nullptr;
        long n = strtol(v.c_str(), &end, 10);
        if (end == v.c_str()) return def;
        return (int)n;
    }
    return def;
}

long long elapsedMs(Clock::time_point t0) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
}

int waitFd(int fd, short events, Clock::time_point deadline) {
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) return 0;
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        int r = ::poll(&pfd, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        return r;
    }
}

bool setNonBlocking(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return false;
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0;
}

// 非阻塞 connect + poll，成功返回已连接 fd，失败返回 -1 并写 err。
int connectTcp(const std::string& host, int port, int timeout_ms, std::string& err) {
    if (host.empty()) {
        err = "host 不能为空";
        return -1;
    }
    if (port < 1 || port > 65535) {
        err = "port 必须在 1..65535";
        return -1;
    }
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    char portbuf[16];
    std::snprintf(portbuf, sizeof(portbuf), "%d", port);
    struct addrinfo* res = nullptr;
    int gai = getaddrinfo(host.c_str(), portbuf, &hints, &res);
    if (gai != 0) {
        err = std::string("解析主机失败: ") + gai_strerror(gai);
        return -1;
    }
    auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    int fd = -1;
    err = "连接超时";
    for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            err = std::string("创建 socket 失败: ") + strerror(errno);
            continue;
        }
        if (!setNonBlocking(fd)) {
            err = std::string("设置非阻塞失败: ") + strerror(errno);
            ::close(fd);
            fd = -1;
            continue;
        }
        int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            err.clear();
            freeaddrinfo(res);
            return fd;
        }
        if (errno != EINPROGRESS) {
            err = std::string("连接失败: ") + strerror(errno);
            ::close(fd);
            fd = -1;
            continue;
        }
        int pr = waitFd(fd, POLLOUT, deadline);
        if (pr == 0) {
            err = "连接超时";
            ::close(fd);
            fd = -1;
            break;
        }
        if (pr < 0) {
            err = std::string("等待连接失败: ") + strerror(errno);
            ::close(fd);
            fd = -1;
            continue;
        }
        int soerr = 0;
        socklen_t slen = sizeof(soerr);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0) soerr = errno;
        if (soerr != 0) {
            err = std::string("连接失败: ") + strerror(soerr);
            ::close(fd);
            fd = -1;
            continue;
        }
        err.clear();
        freeaddrinfo(res);
        return fd;
    }
    freeaddrinfo(res);
    return -1;
}

json tcpConnect(const json& p) {
    std::string host = p.value("host", std::string());
    int port = asInt(p, "port", 0);
    int timeout_ms = asInt(p, "timeout_ms", 3000);
    if (timeout_ms < 100) timeout_ms = 100;
    if (timeout_ms > 30000) timeout_ms = 30000;
    auto t0 = Clock::now();
    std::string err;
    int fd = connectTcp(host, port, timeout_ms, err);
    long long ms = elapsedMs(t0);
    bool reachable = fd >= 0;
    if (fd >= 0) ::close(fd);
    std::string text = reachable ? ("连接成功 " + host + ":" + std::to_string(port) + "，耗时 " + std::to_string(ms) + " ms")
                                 : ("连接失败 " + host + ":" + std::to_string(port) + "：" + err);
    json d;
    d["host"] = host;
    d["port"] = port;
    d["reachable"] = reachable;
    d["latency_ms"] = ms;
    if (!reachable) d["error"] = err;
    d["text"] = text;
    return json{{"ok", reachable}, {"data", d}, {"error", reachable ? "" : err}};
}

// 把 URL 拆成 host/port/path；只接受 http://。
bool parseHttpUrl(const std::string& url, std::string& host, int& port, std::string& path, std::string& err) {
    const std::string scheme = "http://";
    if (url.compare(0, scheme.size(), scheme) != 0) {
        err = "仅支持 http:// 开头的 URL";
        return false;
    }
    size_t pos = scheme.size();
    size_t slash = url.find('/', pos);
    std::string authority = slash == std::string::npos ? url.substr(pos) : url.substr(pos, slash - pos);
    path = slash == std::string::npos ? "/" : url.substr(slash);
    if (authority.empty()) {
        err = "URL 缺少主机名";
        return false;
    }
    host = authority;
    port = 80;
    size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        host = authority.substr(0, colon);
        std::string ps = authority.substr(colon + 1);
        if (ps.empty()) {
            err = "URL 端口为空";
            return false;
        }
        port = atoi(ps.c_str());
        if (port < 1 || port > 65535) {
            err = "URL 端口非法";
            return false;
        }
    }
    if (host.empty()) {
        err = "URL 缺少主机名";
        return false;
    }
    return true;
}

json httpGet(const json& p) {
    std::string url = p.value("url", std::string());
    int timeout_ms = asInt(p, "timeout_ms", 5000);
    int max_bytes = asInt(p, "max_bytes", 4096);
    if (timeout_ms < 100) timeout_ms = 100;
    if (timeout_ms > 30000) timeout_ms = 30000;
    if (max_bytes < 0) max_bytes = 0;
    if (max_bytes > 65536) max_bytes = 65536;
    std::string host, path, err;
    int port = 80;
    auto t0 = Clock::now();
    if (!parseHttpUrl(url, host, port, path, err)) {
        return json{{"ok", false}, {"error", err}};
    }
    int fd = connectTcp(host, port, timeout_ms, err);
    if (fd < 0) {
        long long ms = elapsedMs(t0);
        json d;
        d["url"] = url;
        d["status"] = 0;
        d["latency_ms"] = ms;
        d["size"] = 0;
        d["error"] = err;
        d["text"] = "请求失败：" + err;
        return json{{"ok", false}, {"data", d}, {"error", err}};
    }
    auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host;
    if (port != 80) req += ":" + std::to_string(port);
    req += "\r\nUser-Agent: rtunnel-plugin/" + std::string(rt_plugin_meta_relay_netprobe::version) +
           "\r\nAccept: */*\r\nConnection: close\r\n\r\n";
    size_t sent = 0;
    while (sent < req.size()) {
        if (waitFd(fd, POLLOUT, deadline) <= 0) {
            ::close(fd);
            json d{{"url", url}, {"status", 0}, {"latency_ms", elapsedMs(t0)}, {"size", 0}, {"error", "发送请求超时"}, {"text", "发送请求超时"}};
            return json{{"ok", false}, {"data", d}, {"error", "发送请求超时"}};
        }
        ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            err = std::string("发送请求失败: ") + strerror(errno);
            ::close(fd);
            json d{{"url", url}, {"status", 0}, {"latency_ms", elapsedMs(t0)}, {"size", 0}, {"error", err}, {"text", err}};
            return json{{"ok", false}, {"data", d}, {"error", err}};
        }
        sent += (size_t)n;
    }
    // 先读到响应头结束，再最多保留 max_bytes 响应体，避免大响应撑爆内存。
    std::string raw;
    std::string body;
    size_t headerEnd = std::string::npos;
    bool bodyTruncated = false;
    char buf[4096];
    for (;;) {
        int pr = waitFd(fd, POLLIN, deadline);
        if (pr <= 0) {
            err = pr == 0 ? "读取响应超时" : (std::string("读取响应失败: ") + strerror(errno));
            break;
        }
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            err = std::string("读取响应失败: ") + strerror(errno);
            break;
        }
        if (n == 0) break;
        if (headerEnd == std::string::npos) {
            raw.append(buf, (size_t)n);
            headerEnd = raw.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                body = raw.substr(headerEnd + 4);
                if ((int)body.size() > max_bytes) {
                    body.resize((size_t)max_bytes);
                    bodyTruncated = true;
                }
                headerEnd += 4;
            } else if (raw.size() > 65536) {
                err = "响应头过大";
                raw.clear();
                break;
            }
        } else {
            size_t before = body.size();
            size_t room = (size_t)max_bytes > before ? (size_t)max_bytes - before : 0;
            if (room > 0) {
                size_t take = (size_t)n < room ? (size_t)n : room;
                body.append(buf, take);
            }
            if (before + (size_t)n > (size_t)max_bytes) bodyTruncated = true;
        }
        // 头部都没读全时无法判断是否结束；读全后一旦超过上限就停
        if (headerEnd != std::string::npos && bodyTruncated) break;
    }
    ::close(fd);
    long long ms = elapsedMs(t0);
    int status = 0;
    if (headerEnd != std::string::npos) {
        size_t eol = raw.find("\r\n");
        std::string line = raw.substr(0, eol == std::string::npos ? headerEnd : eol);
        size_t sp = line.find(' ');
        if (sp != std::string::npos) status = atoi(line.c_str() + sp + 1);
    } else if (err.empty()) {
        err = "响应格式非法";
    }
    bool ok = err.empty() && status >= 200 && status < 400;
    json d;
    d["url"] = url;
    d["status"] = status;
    d["latency_ms"] = ms;
    d["size"] = (long long)body.size();
    d["truncated"] = bodyTruncated;
    if (!err.empty()) d["error"] = err;
    std::string text = "GET " + url + " → " + (status ? std::to_string(status) : std::string("无响应"));
    text += "，" + std::to_string(ms) + " ms";
    if (!err.empty()) text += "，" + err;
    if (!body.empty()) text += "\n\n" + body;
    if (bodyTruncated) text += "\n[响应体已截断]";
    d["text"] = text;
    return json{{"ok", ok}, {"data", d}, {"error", ok ? "" : (err.empty() ? "HTTP 状态码 " + std::to_string(status) : err)}};
}

const rt_host_api* g_host = nullptr;

json about() {
    json d;
    d["plugin_version"] = rt_plugin_meta_relay_netprobe::version;
    const char* hk = (g_host && g_host->host_kind) ? g_host->host_kind() : "";
    const char* hv = (g_host && g_host->host_version) ? g_host->host_version() : "";
    d["host_kind"] = hk ? hk : "";
    d["host_version"] = hv ? hv : "";
    return json{{"ok", true}, {"data", d}};
}

} // namespace

extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    static const rt_plugin_desc kDesc = {
        RT_PLUGIN_ABI,
        rt_plugin_meta_relay_netprobe::id,
        rt_plugin_meta_relay_netprobe::name,
        rt_plugin_meta_relay_netprobe::version,
        rt_plugin_meta_relay_netprobe::description,
        kUi,
        kOps,
        rt_plugin_meta_relay_netprobe::arch,
        nullptr,
        rt_plugin_meta_relay_netprobe::default_enabled,
        __DATE__,
        rt_plugin_meta_relay_netprobe::kind,
        rt_plugin_meta_relay_netprobe::host_min,
    };
    return &kDesc;
}

static json runPlugin(const std::string& name, const json& p) {
    if (name == "tcp_connect") return tcpConnect(p);
    if (name == "http_get") return httpGet(p);
    if (name == "about") return about();
    return json{{"ok", false}, {"error", "unsupported op: " + name}};
}

extern "C" __attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_host = host;
    return 0;
}

RT_PLUGIN_INVOKE(runPlugin, "网络探测插件执行失败")

extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) { free(s); }
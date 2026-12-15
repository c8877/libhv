#pragma once
// 设备本地页（agent / client）与管理台共用的 Web 小工具：
// 监听地址解析、回环判断、Origin/Host 同源校验、内嵌静态资源（ETag/gzip/懒解压）。
//
// 纯 header（inline）：三端都只链自己需要的 common 源文件，不再为一个函数
// 往每个 target 的源文件表里补一行。

#include "HttpServer.h"
#include "common/gzip_util.hpp"
#include "common/http_encoding.hpp"

#include <cctype>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace rtweb {

inline bool loopbackHost(const std::string& host) {
    return host == "127.0.0.1" || host == "localhost" || host == "::1" || host == "::ffff:127.0.0.1";
}

// "8080" / "127.0.0.1:8080" / ":8080" / "0.0.0.0:8080" / "[::1]:8080"
// 省略主机时监听回环；省略端口时用 default_port（agent 8080 / client 8081）。
inline bool parseListen(const std::string& spec, int default_port, std::string& host, int& port,
                        std::string& err) {
    std::string s = spec.empty() ? "127.0.0.1:" + std::to_string(default_port) : spec;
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

// 浏览器发起的跨站写请求：Origin 的 authority 必须与 Host 完全一致（大小写不敏感）。
// 没有 Origin 的请求（curl、脚本）放行，由各服务的令牌/回环约束兜底。
inline bool originMatchesHost(const std::string& origin, const std::string& host) {
    if (origin.empty()) return true;
    if (host.empty()) return false;
    size_t sp = origin.find("://");
    if (sp == std::string::npos) return false;
    std::string authority = origin.substr(sp + 3);
    size_t slash = authority.find('/');
    if (slash != std::string::npos) authority = authority.substr(0, slash);
    auto lower = [](std::string v) {
        for (char& c : v) c = (char)tolower((unsigned char)c);
        return v;
    };
    return lower(authority) == lower(host);
}

// 内嵌静态资源：构建期已 gzip，浏览器按 Accept-Encoding 拿压缩体；
// 非 gzip 客户端首次访问时解压一份缓存。ETag 按内容算一次（压缩体/正文各一个）。
struct WebAsset {
    WebAsset() = default;
    WebAsset(const unsigned char* b, unsigned int n, bool g) : blob(b), len(n), gzip(g) {}

    const unsigned char* blob = nullptr;
    unsigned int len = 0;
    bool gzip = false;
    std::mutex mu;
    std::string plain;
    bool plain_ready = false;
    std::string etag_gz;
    std::string etag_raw;

    std::string etag(bool compressed) {
        std::string& slot = compressed ? etag_gz : etag_raw;
        if (!slot.empty()) return slot;
        uint64_t h = 1469598103934665603ULL;
        for (unsigned int i = 0; i < len; ++i) {
            h ^= blob[i];
            h *= 1099511628211ULL;
        }
        char buf[48];
        snprintf(buf, sizeof buf, "\"%x-%08x%s\"", (unsigned)len, (unsigned)(h ^ (h >> 32)),
                 compressed ? "-g" : "-p");
        slot = buf;
        return slot;
    }

    const std::string& plainBody() {
        std::lock_guard<std::mutex> lk(mu);
        if (!plain_ready) plain_ready = gzipDecompress((const char*)blob, len, plain);
        return plain;
    }
};

// 发送一个内嵌资源：支持 gzip 协商、ETag/304、未压缩客户端懒解压。
// cacheControl 由调用方定：本地页用 no-store，带版本号的资源可放宽。
inline int serveAsset(HttpRequest* req, HttpResponse* resp, WebAsset& a, http_content_type type,
                      const char* cacheControl = "no-cache") {
    bool compressed = a.gzip && hvAcceptsEncoding(req->GetHeader("Accept-Encoding"), "gzip");
    std::string etag = a.etag(compressed);
    resp->content_type = type;
    resp->SetHeader("ETag", etag);
    resp->SetHeader("Cache-Control", cacheControl);
    resp->SetHeader("Vary", "Accept-Encoding");
    resp->SetHeader("X-Content-Type-Options", "nosniff");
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
    resp->body = a.plainBody();
    return 200;
}

} // namespace rtweb

#pragma once

// rtunnel-client 管理面 HTTP(S) 公共小件：repo 文件仓库与 plugin 插件仓库共用。
// 只依赖 libhv HttpClient，不建立隧道；鉴权用 atk- 管理令牌。
#include "common/url_encoding.hpp"
#include "cpputil/hstring.h"
#include "cpputil/json.hpp"

#include "http/client/HttpClient.h"
#include "hssl.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <string>
#include <vector>

struct ClientHttpOpts {
    std::string rt;          // https://host:9443
    std::string atk;         // atk-...
    std::string atk_file;
    std::string tls_ca;
    bool        insecure = false;
    int         timeout = 60;
};

inline bool clientHttpInit(ClientHttpOpts& opt, std::string& err) {
    if (opt.rt.empty()) {
        const char* rt = getenv("RT");
        if (rt) opt.rt = rt;
    }
    if (opt.rt.empty()) { err = "缺少 --rt（或环境变量 RT）"; return false; }
    while (!opt.rt.empty() && opt.rt.back() == '/') opt.rt.pop_back();
    if (opt.rt.rfind("https://", 0) != 0 && opt.rt.rfind("http://", 0) != 0) {
        err = "--rt 需要 http:// 或 https:// 开头";
        return false;
    }
    if (opt.atk.empty() && !opt.atk_file.empty()) {
        std::ifstream f(opt.atk_file);
        if (!f) { err = "读不到 --atk-file: " + opt.atk_file; return false; }
        std::string line;
        while (std::getline(f, line)) {
            line = hv::trim(line);
            if (!line.empty()) { opt.atk = line; break; }
        }
    }
    if (opt.atk.empty()) {
        const char* atk = getenv("ATK");
        if (atk) opt.atk = atk;
    }
    if (opt.atk.empty()) { err = "缺少管理令牌：--atk-file / --atk / ATK"; return false; }
    if (opt.atk.rfind("atk-", 0) != 0) {
        err = "管理令牌需要 atk- 前缀（rtk- 不能访问管理面仓库）";
        return false;
    }
    return true;
}

inline bool clientHttpIsHttps(const std::string& rt) {
    return rt.rfind("https://", 0) == 0;
}

// 返回 HTTP 状态码；0 表示传输层失败（err 里带原因）。
// content_type 仅在 body 非空时写入；JSON 接口传 "application/json"。
inline int clientHttpCall(const ClientHttpOpts& opt, bool https, const char* method,
                          const std::string& path_and_query, const std::string& body,
                          std::string& resp_body, std::string& err,
                          const char* content_type = "application/octet-stream") {
    hv::HttpClient cli;
    if (https && (opt.insecure || !opt.tls_ca.empty())) {
        hssl_ctx_opt_t ssl_opt;
        memset(&ssl_opt, 0, sizeof(ssl_opt));
        ssl_opt.endpoint = HSSL_CLIENT;
        ssl_opt.verify_peer = opt.insecure ? 0 : 1;
        if (!opt.tls_ca.empty()) ssl_opt.ca_file = opt.tls_ca.c_str();
        if (cli.newSslCtx(&ssl_opt) != 0) {
            err = "初始化 TLS 失败";
            return 0;
        }
    }

    HttpRequest req;
    req.method = http_method_enum(method);
    req.url = opt.rt + path_and_query;
    req.timeout = opt.timeout;
    req.headers["Authorization"] = "Bearer " + opt.atk;
    req.headers["Accept"] = "application/json";
    if (!body.empty()) {
        req.headers["Content-Type"] = content_type;
        req.body = body;
    }

    HttpResponse resp;
    int ret = cli.send(&req, &resp);
    if (ret != 0) {
        err = "请求失败: " + std::string(strerror(errno ? errno : 0));
        return 0;
    }
    resp_body = resp.body;
    return resp.status_code;
}

inline std::string clientErrText(const std::string& body) {
    nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (!j.is_discarded() && j.is_object() && j.contains("error") && j["error"].is_string())
        return j["error"].get<std::string>();
    return body.size() > 200 ? body.substr(0, 200) : body;
}

inline bool clientIsFile(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

inline long long clientFileSize(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return -1;
    return (long long)st.st_size;
}

inline std::string clientBaseName(const std::string& p) {
    size_t pos = p.find_last_of('/');
    return pos == std::string::npos ? p : p.substr(pos + 1);
}

inline bool clientReadAt(const std::string& path, size_t off, size_t len, std::string& out,
                         std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "打不开 " + path; return false; }
    f.seekg((std::streamoff)off);
    out.resize(len);
    f.read(&out[0], (std::streamsize)len);
    if ((size_t)f.gcount() != len) { err = "读取 " + path + " 失败"; return false; }
    return true;
}

inline void clientProgress(const char* what, long long done, long long total, bool quiet) {
    if (quiet) return;
    if (total > 0) {
        fprintf(stderr, "\r%s %lld/%lld (%.1f%%)", what, done, total, 100.0 * (double)done / (double)total);
    } else {
        fprintf(stderr, "\r%s %lld", what, done);
    }
    if (total > 0 && done >= total) fputc('\n', stderr);
    fflush(stderr);
}

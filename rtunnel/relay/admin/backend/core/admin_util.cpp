#include "core/admin_util.hpp"
#include "core/cookie_util.hpp"

std::string adminCookieValue(const HttpContextPtr& ctx, const std::string& key) {
    const HttpCookie& ck = ctx->request->GetCookie(key.c_str());
    if (!ck.name.empty()) return ck.value;
    return adminCookieFromHeader(ctx->header("Cookie"), key);
}

bool adminReqIsHttps(const HttpContextPtr& ctx) {
    if (ctx->request && ctx->request->scheme == "https") return true;
    return ctx->header("X-Forwarded-Proto") == "https";
}

std::string adminMaskUrl(const std::string& url) {
    if (url.empty()) return "";
    size_t scheme = url.find("://");
    size_t host_start = scheme == std::string::npos ? 0 : scheme + 3;
    size_t slash = url.find('/', host_start);
    std::string head = url.substr(0, slash == std::string::npos ? url.size() : slash);
    std::string tail = url.size() > 4 ? url.substr(url.size() - 4) : url;
    return head + "/…" + tail;
}

// 管理台 API 的统一错误响应
#pragma once

#include "core/admin_server.hpp"
#include "cpputil/json.hpp"

#include <string>

// 直接回写 {"error": msg} 与指定状态码，供各 API 文件复用
inline void apiError(const HttpContextPtr& ctx, int status, const std::string& msg) {
    ctx->response->status_code = (http_status)status;
    nlohmann::json j;
    j["error"] = msg;
    ctx->send(j.dump());
}

inline void apiBad(const HttpContextPtr& ctx, const std::string& msg) {
    apiError(ctx, HTTP_STATUS_BAD_REQUEST, msg);
}

inline void apiNotFound(const HttpContextPtr& ctx, const std::string& msg) {
    apiError(ctx, HTTP_STATUS_NOT_FOUND, msg);
}

// 读取 JSON 对象 body：解析失败或不是对象时直接回 400 {"error":"bad json"}。
// 调用方只处理成功路径；数组、空 body、非 JSON 都算失败（与原来的写法一致）。
inline bool reqObj(const HttpContextPtr& ctx, nlohmann::json& out) {
    out = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (out.is_discarded() || !out.is_object()) {
        apiBad(ctx, "bad json");
        return false;
    }
    return true;
}

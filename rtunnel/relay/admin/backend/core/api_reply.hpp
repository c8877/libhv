// 管理台 API 的统一错误响应
#pragma once

#include "core/admin_server.hpp"
#include "cpputil/json.hpp"

#include <cstdlib>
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
// body 解析成 JSON 对象：坏 JSON / 数组 / 字符串 / 数字 / null 都当空对象。
// 不要写 json::parse(ctx->body(), nullptr, false).value("k", d)：body 是数组时
// value() 抛 type_error 306，异常从 handler 逃出去会 std::terminate 掉整个 relay
// （一条请求把所有人的隧道一起断掉）。
inline nlohmann::json reqBodyObj(const HttpContextPtr& ctx) {
    nlohmann::json j = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return nlohmann::json::object();
    return j;
}

inline bool reqObj(const HttpContextPtr& ctx, nlohmann::json& out) {
    out = nlohmann::json::parse(ctx->body(), nullptr, false);
    if (out.is_discarded() || !out.is_object()) {
        apiBad(ctx, "bad json");
        return false;
    }
    return true;
}

// 成功响应：{"ok":true}。写接口都用它，别各拼一遍。
inline void apiOk(const HttpContextPtr& ctx) {
    ctx->send("{\"ok\":true}");
}

// 成功响应（带数据）：直接序列化传入的 json，不再各处写 send(j.dump())。
// 需要包成 {"ok":true,"data":...} 的接口自己拼 json，避免这里再定义一层信封语义——
// 管理面既有 {"items":[...]} 也有 {"data":{...}}，统一信封属于接口设计变更，
// 不该由响应 helper 偷偷决定。
inline void apiJson(const HttpContextPtr& ctx, const nlohmann::json& j) {
    ctx->send(j.dump());
}

// 写接口的成功回执：{"ok":true,"id":...} 这类固定形状
inline void apiOkJson(const HttpContextPtr& ctx, nlohmann::json extra) {
    extra["ok"] = true;
    ctx->send(extra.dump());
}

// 取请求字段。类型不对/缺失时返回默认值，调用方不必自己 contains + is_string。
// 只在 body 是对象时有意义；非对象一律按「字段缺失」处理。
inline long long reqInt(const nlohmann::json& req, const char* key, long long defv = 0) {
    if (!req.is_object()) return defv;
    auto it = req.find(key);
    if (it == req.end()) return defv;
    if (it->is_number_integer()) return it->get<long long>();
    if (it->is_number()) return (long long)it->get<double>();
    if (it->is_string()) return atoll(it->get<std::string>().c_str());
    return defv;
}

inline bool reqBool(const nlohmann::json& req, const char* key, bool defv = false) {
    if (!req.is_object()) return defv;
    auto it = req.find(key);
    if (it == req.end()) return defv;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0;
    if (it->is_string()) {
        std::string v = it->get<std::string>();
        return v == "1" || v == "true" || v == "yes" || v == "on";
    }
    return defv;
}

inline std::string reqStr(const nlohmann::json& req, const char* key,
                          const std::string& defv = std::string()) {
    if (!req.is_object()) return defv;
    auto it = req.find(key);
    if (it == req.end()) return defv;
    if (it->is_string()) return it->get<std::string>();
    if (it->is_boolean()) return *it ? std::string("true") : std::string("false");
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    return defv;
}

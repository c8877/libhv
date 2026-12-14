#pragma once
// 插件入口的公共样板：参数解析、应答分配、异常兜底。
//
// 只依赖 libc 与 cpputil/json.hpp（头文件），不链接 libhv，也不加新依赖；
// 跨边界的仍是 JSON 字符串，与 rt_plugin.h 的 ABI 约定一致。
//
// 插件里只写业务分派，不再各自 memcpy 一遍应答：
//
//   static nlohmann::json runPlugin(const std::string& op, const nlohmann::json& p) {
//       if (op == "list") return listJson(p);
//       return {{"ok", false}, {"error", "不支持的操作: " + op}};
//   }
//   RT_PLUGIN_INVOKE(runPlugin, "服务管理返回异常")
//
// 展开出来的 rt_plugin_invoke 与以前逐份手写的语义相同：
//   - params 不是 JSON 对象（含空串、非法 JSON）时按空对象处理；
//   - runPlugin 返回非对象时用 err_text 兜底；
//   - 抛异常时转成 {"ok":false,"error":...}，不让异常穿出 C ABI。
// 差别只在出错文案：异常会带上 what()，方便现场定位。

#include "rt_plugin.h"

#include "cpputil/json.hpp"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

namespace rtplugin {

using json = nlohmann::json;

// 宿主用 rt_plugin_free 释放，所以必须 malloc；分配失败返回 nullptr。
inline char* reply(const json& out) {
    std::string body = out.dump();
    char* s = (char*)std::malloc(body.size() + 1);
    if (!s) return nullptr;
    std::memcpy(s, body.data(), body.size());
    s[body.size()] = '\0';
    return s;
}

// 参数是 JSON 对象就用它，否则按空对象处理（与旧实现的 `is_discarded || !object` 一致）。
inline json args(const char* params_json) {
    if (!params_json || !*params_json) return json::object();
    json j = json::parse(params_json, nullptr, false);
    return (j.is_discarded() || !j.is_object()) ? json::object() : j;
}

inline char* dispatch(const std::string& name, const json& p,
                      json (*run)(const std::string&, const json&), const char* err_text) {
    try {
        json out = run(name, p);
        if (!out.is_object()) out = json{{"ok", false}, {"error", err_text}};
        return reply(out);
    }
    catch (const std::exception& e) {
        return reply(json{{"ok", false}, {"error", std::string(err_text) + "：" + e.what()}});
    }
    catch (...) {
        return reply(json{{"ok", false}, {"error", err_text}});
    }
}

} // namespace rtplugin

// 生成 rt_plugin_invoke。可写在 extern "C" 块里，也可单独写（本身带 extern "C"）。
#define RT_PLUGIN_INVOKE(run_fn, err_text)                                              \
    extern "C" __attribute__((visibility("default"))) char* rt_plugin_invoke(            \
        const char* op, const char* params_json) {                                      \
        std::string rt_op_ = op ? op : "";                                              \
        nlohmann::json rt_p_ = rtplugin::args(params_json);                              \
        return rtplugin::dispatch(rt_op_, rt_p_, run_fn, err_text);                      \
    }                                                                                   \
    static_assert(true, "RT_PLUGIN_INVOKE 展开失败");

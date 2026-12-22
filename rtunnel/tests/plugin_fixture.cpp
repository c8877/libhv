// 单测用测试插件：仅用于验证 ABI/kind/host_min 校验、只读/写 op 元数据与宿主信息注入。
#include "rt_plugin.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef TEST_PLUGIN_ID
#define TEST_PLUGIN_ID "test-fixture"
#endif
#ifndef TEST_PLUGIN_KIND
#define TEST_PLUGIN_KIND "agent"
#endif
#ifndef TEST_PLUGIN_HOST_MIN
#define TEST_PLUGIN_HOST_MIN "0.0.0"
#endif
#ifndef TEST_PLUGIN_ABI
#define TEST_PLUGIN_ABI 3
#endif

static const rt_host_api* g_host = nullptr;

static const char* kUi = R"JSON({"schema_version":4,"order":900,"category":"测试","title":"测试插件","nav":[]})JSON";
static const char* kOps = R"JSON([
 {"name":"ping","title":"读取宿主","write":false},
 {"name":"write","title":"写入测试","write":true,"timeout_ms":1000}
])JSON";

extern "C" __attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    static const rt_plugin_desc kDesc = {
        TEST_PLUGIN_ABI,
        TEST_PLUGIN_ID,
        "测试插件",
        "0.1.0",
        "单测用测试插件",
        kUi,
        kOps,
        "all",
        nullptr,
        1,
        __DATE__,
        TEST_PLUGIN_KIND,
        TEST_PLUGIN_HOST_MIN,
    };
    return &kDesc;
}

extern "C" __attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_host = host;
    return 0;
}

extern "C" __attribute__((visibility("default"))) char* rt_plugin_invoke(const char* op, const char* params_json) {
    (void)params_json;
    std::string o = op ? op : "";
    if (o != "ping" && o != "write") {
        const char* msg = "{\"ok\":false,\"error\":\"unsupported op\"}";
        char* s = (char*)std::malloc(std::strlen(msg) + 1);
        if (s) std::strcpy(s, msg);
        return s;
    }
    const char* hk = (g_host && g_host->host_kind) ? g_host->host_kind() : "";
    const char* hv = (g_host && g_host->host_version) ? g_host->host_version() : "";
    std::string out = std::string("{\"ok\":true,\"data\":{\"op\":\"") + o +
                      "\",\"host_kind\":\"" + (hk ? hk : "") + "\",\"host_version\":\"" + (hv ? hv : "") +
                      "\",\"wrote\":true}}";
    char* s = (char*)std::malloc(out.size() + 1);
    if (!s) return nullptr;
    std::memcpy(s, out.data(), out.size());
    s[out.size()] = '\0';
    return s;
}

extern "C" __attribute__((visibility("default"))) void rt_plugin_free(char* s) { std::free(s); }

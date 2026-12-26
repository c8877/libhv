#include "rt_plugin.h"
#include "cpputil/json.hpp"

#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <string>

using nlohmann::json;
using entry_fn = const rt_plugin_desc* (*)(void);
using init_fn = int (*)(const rt_host_api*);
using invoke_fn = char* (*)(const char*, const char*);
using free_fn = void (*)(char*);
using shutdown_fn = void (*)(void);

static const char* host_kind() { return "agent"; }
static const char* host_version() { return "1.6.272"; }
static const char* data_dir() { return "/tmp/rtunnel-benchmark-data"; }
static const char* agent_version() { return "1.6.272"; }
static const char* helper_id() { return "benchmark-disabled"; }
static const char* root_call(const char*, const char*, int) {
    return "{\"ok\":false,\"error\":\"benchmark root calls disabled\"}";
}
static void log_fn(int, const char*) {}

static void emit(const json& value) {
    std::fputs(value.dump().c_str(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s plugin.so [op ...]\n", argv[0]);
        return 2;
    }
    void* handle = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* error = dlerror();
        emit(json{{"kind", "error"}, {"error", error ? error : "dlopen failed"}});
        return 3;
    }
    auto entry = reinterpret_cast<entry_fn>(dlsym(handle, "rt_plugin_entry"));
    auto init = reinterpret_cast<init_fn>(dlsym(handle, "rt_plugin_init"));
    auto shutdown = reinterpret_cast<shutdown_fn>(dlsym(handle, "rt_plugin_shutdown"));
    auto invoke = reinterpret_cast<invoke_fn>(dlsym(handle, "rt_plugin_invoke"));
    auto release = reinterpret_cast<free_fn>(dlsym(handle, "rt_plugin_free"));
    if (!entry || !invoke || !release) {
        emit(json{{"kind", "error"}, {"error", "required ABI symbol missing"}});
        dlclose(handle);
        return 4;
    }
    const rt_plugin_desc* desc = entry();
    if (!desc) {
        emit(json{{"kind", "error"}, {"error", "rt_plugin_entry returned null"}});
        dlclose(handle);
        return 5;
    }
    json ui = json::object();
    json ops = json::array();
    try {
        if (desc->ui_json && *desc->ui_json) ui = json::parse(desc->ui_json);
        if (desc->ops_json && *desc->ops_json) ops = json::parse(desc->ops_json);
    } catch (...) {
        emit(json{{"kind", "error"}, {"error", "descriptor JSON is invalid"}});
        dlclose(handle);
        return 6;
    }
    emit(json{{"kind", "descriptor"}, {"abi", desc->abi}, {"id", desc->id ? desc->id : ""},
              {"name", desc->name ? desc->name : ""}, {"version", desc->version ? desc->version : ""},
              {"kind_value", desc->kind ? desc->kind : ""}, {"host_min", desc->host_min ? desc->host_min : ""},
              {"ui", ui}, {"ops", ops}});

    if (init) {
        rt_host_api host{};
        host.size = sizeof(host);
        host.root_call = root_call;
        host.log = log_fn;
        host.data_dir = data_dir;
        host.agent_version = agent_version;
        host.helper_id = helper_id;
        host.host_kind = host_kind;
        host.host_version = host_version;
        if (init(&host) != 0) {
            emit(json{{"kind", "error"}, {"error", "rt_plugin_init failed"}});
            dlclose(handle);
            return 7;
        }
    }
    for (int i = 2; i < argc; ++i) {
        const std::string op = argv[i];
        char* result = invoke(op.c_str(), "{}");
        if (!result) {
            emit(json{{"kind", "result"}, {"op", op}, {"value", nullptr}, {"error", "invoke returned null"}});
            continue;
        }
        try {
            emit(json{{"kind", "result"}, {"op", op}, {"value", json::parse(result)}});
        } catch (...) {
            emit(json{{"kind", "result"}, {"op", op}, {"value", result}, {"parse_error", true}});
        }
        release(result);
    }
    if (shutdown) shutdown();
    dlclose(handle);
    return 0;
}

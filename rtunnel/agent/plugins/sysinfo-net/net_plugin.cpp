// 网络快照插件（sysinfo-net）。
//
// TCP/UDP/UNIX/IPC 的采集与 IPC 30s 缓存都搬到这里：IPC 要 fork 三次 lsipc，
// 缓存放插件里，agent 核心只转发 op，不再链接 net_service.cpp。
#include "net_service.hpp"
#include "rt_plugin.h"

#include "cpputil/json.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

using nlohmann::json;

namespace {

std::mutex g_mu;
json g_ipc_cache;
uint64_t g_ipc_ts = 0;

uint64_t nowMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// 采集一帧网络快照。会 fork lsipc，调用方必须放在工作线程。
std::string snapshotJson(const json& rj) {
    rtnet::Options opt;
    opt.scope = rj.value("scope", std::string("all"));
    if (!rtnet::scopeValid(opt.scope)) opt.scope = "all";
    opt.with_proc = rj.value("proc", true);
    opt.page = rj.value("page", 1);
    opt.page_size = rj.value("page_size", 10);
    opt.q = rj.value("q", std::string());
    opt.sort = rj.value("sort", std::string());
    opt.dir = rj.value("dir", 0);
    opt.listen_only = rj.value("listen", false);
    opt.utype = rj.value("utype", std::string("all"));
    opt.ipc_kind = rj.value("ipc_kind", std::string("shm"));
    bool refresh = rj.value("refresh", false);
    bool want_ipc = (opt.scope == "ipc" || opt.scope == "all");

    // IPC 采集要 fork 三次，30s 内复用上次结果；tcp/udp/unix 每次都实时读
    json cached;
    bool fresh = false;
    if (want_ipc && !refresh) {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_ipc_cache.is_null() && nowMs() - g_ipc_ts < 30000) {
            cached = g_ipc_cache;
            fresh = true;
        }
    }
    opt.with_ipc = want_ipc && !fresh;

    std::string err;
    json out = rtnet::collect(opt, err);
    if (!err.empty()) out["error"] = err;
    if (out.contains("ipc")) {
        json full = out["ipc"];
        {
            std::lock_guard<std::mutex> lk(g_mu);
            g_ipc_cache = full;
            g_ipc_ts = nowMs();
        }
        out["ipc"] = rtnet::pageIpc(full, opt);
    }
    else if (fresh) {
        out["ipc"] = rtnet::pageIpc(cached, opt);
        if (out.contains("summary")) out["summary"]["ipc"] = cached.value("total", 0);
    }
    return out.dump();
}

const char* kOps = R"JSON([
 {"name":"snapshot","title":"网络快照","write":false}
])JSON";

const char* kUi = R"JSON({
 "title": "网络快照",
 "nav": [
  {
   "id": "net",
   "label": "连接",
   "cards": [
    {
     "id": "net-sum",
     "type": "kv",
     "title": "连接统计",
     "load": "snapshot",
     "load_params": {
      "scope": "all",
      "proc": false
     },
     "columns": 3,
     "items": [
      {
       "label": "TCP",
       "key": "summary.tcp"
      },
      {
       "label": "UDP",
       "key": "summary.udp"
      },
      {
       "label": "UNIX",
       "key": "summary.unix"
      },
      {
       "label": "IPC",
       "key": "summary.ipc"
      },
      {
       "label": "采集时间",
       "key": "ts",
       "format": "time_ms"
      }
     ]
    },
    {
     "id": "net-listen",
     "type": "table",
     "title": "监听中的 TCP",
     "load": "snapshot",
     "load_params": {
      "scope": "tcp",
      "listen": true,
      "page_size": 20
     },
     "data_path": "tcp.entries",
     "page_size": 20,
     "columns": [
      {
       "key": "local_addr",
       "label": "本地地址",
       "format": "mono",
       "width": 300
      },
      {
       "key": "local_port",
       "label": "端口",
       "width": 100,
       "align": "right"
      },
      {
       "key": "state",
       "label": "状态",
       "width": 120
      },
      {
       "key": "comm",
       "label": "进程",
       "min_width": 140
      },
      {
       "key": "pid",
       "label": "PID",
       "width": 90,
       "align": "right"
      },
      {
       "key": "__fill",
       "label": "",
       "filler": true,
       "sortable": false
      }
     ],
     "sub": "可点表头按地址/端口/进程排序",
     "server_page": true,
     "total_path": "tcp.matched",
     "sort_map": {
      "local_addr": "local_addr",
      "local_port": "local_port",
      "state": "state",
      "comm": "comm",
      "pid": "pid"
     },
     "hide_empty_columns": true
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysinfo-net",
    "网络快照",
    "1.2.0",
    "TCP/UDP/UNIX/IPC 连接快照",
    kUi,
    kOps,
    "all",
    nullptr,
    1,
    __DATE__,
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) char* rt_plugin_invoke(const char* op, const char* params_json) {
    json p = params_json ? json::parse(params_json, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    std::string name = op ? op : "";
    json out;
    if (name == "snapshot") {
        std::string body = snapshotJson(p);
        json data = json::parse(body, nullptr, false);
        if (!data.is_object()) data = json{{"error", "网络快照返回异常"}};
        out = data.contains("error") ? json{{"ok", false}, {"error", data["error"]}}
                                     : json{{"ok", true}, {"data", data}};
    }
    else {
        out = json{{"ok", false}, {"error", "不支持的操作: " + name}};
    }
    std::string body = out.dump();
    char* s = (char*)malloc(body.size() + 1);
    if (!s) return nullptr;
    memcpy(s, body.data(), body.size());
    s[body.size()] = '\0';
    return s;
}

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"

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
    },
    {
     "id": "net-udp",
     "type": "table",
     "title": "UDP",
     "sub": "无连接协议，状态多为 UNCONN",
     "load": "snapshot",
     "load_params": {
      "scope": "udp",
      "page_size": 20
     },
     "data_path": "udp.entries",
     "page_size": 20,
     "refresh_ms": 8000,
     "server_page": true,
     "total_path": "udp.matched",
     "columns": [
      {
       "key": "local_addr",
       "label": "本地地址",
       "width": 260,
       "format": "mono"
      },
      {
       "key": "local_port",
       "label": "端口",
       "width": 90
      },
      {
       "key": "remote_addr",
       "label": "远端地址",
       "width": 220,
       "format": "mono"
      },
      {
       "key": "remote_port",
       "label": "远端端口",
       "width": 100
      },
      {
       "key": "state",
       "label": "状态",
       "width": 110
      },
      {
       "key": "pid",
       "label": "PID",
       "width": 80
      },
      {
       "key": "comm",
       "label": "进程",
       "min_width": 140
      }
     ],
     "sort_map": {
      "local_addr": "local_addr",
      "local_port": "local_port",
      "state": "state",
      "pid": "pid",
      "comm": "comm"
     },
     "hide_empty_columns": true,
     "empty": "没有连接"
    },
    {
     "id": "net-unix",
     "type": "table",
     "title": "UNIX 套接字",
     "sub": "按路径/状态/进程排序",
     "load": "snapshot",
     "load_params": {
      "scope": "unix",
      "page_size": 20
     },
     "data_path": "unix.entries",
     "page_size": 20,
     "refresh_ms": 8000,
     "server_page": true,
     "total_path": "unix.matched",
     "columns": [
      {
       "key": "path",
       "label": "路径",
       "min_width": 260,
       "format": "mono"
      },
      {
       "key": "type",
       "label": "类型",
       "width": 90
      },
      {
       "key": "state",
       "label": "状态",
       "width": 100
      },
      {
       "key": "inode",
       "label": "inode",
       "width": 110
      },
      {
       "key": "pid",
       "label": "PID",
       "width": 80
      },
      {
       "key": "comm",
       "label": "进程",
       "min_width": 140
      }
     ],
     "sort_map": {
      "path": "path",
      "type": "type",
      "state": "state",
      "inode": "inode",
      "pid": "pid",
      "comm": "comm"
     },
     "hide_empty_columns": true,
     "empty": "没有 UNIX 套接字"
    },
    {
     "id": "net-ipc-shm",
     "type": "table",
     "title": "共享内存 SHM",
     "sub": "System V 共享内存段",
     "load": "snapshot",
     "load_params": {
      "scope": "ipc",
      "ipc_kind": "shm",
      "page_size": 15
     },
     "data_path": "ipc.shm",
     "page_size": 15,
     "refresh_ms": 15000,
     "server_page": true,
     "total_path": "ipc.matched",
     "columns": [
      {
       "key": "id",
       "label": "ID",
       "width": 80,
       "format": "mono"
      },
      {
       "key": "key",
       "label": "key",
       "width": 110,
       "format": "mono"
      },
      {
       "key": "owner",
       "label": "属主",
       "width": 100
      },
      {
       "key": "perms",
       "label": "权限",
       "width": 90,
       "format": "mono"
      },
      {
       "key": "size",
       "label": "大小",
       "width": 100
      },
      {
       "key": "nattch",
       "label": "附加",
       "width": 80
      }
     ],
     "hide_empty_columns": true,
     "empty": "没有 共享内存 SHM"
    },
    {
     "id": "net-ipc-msg",
     "type": "table",
     "title": "消息队列 MSG",
     "sub": "System V 消息队列",
     "load": "snapshot",
     "load_params": {
      "scope": "ipc",
      "ipc_kind": "msg",
      "page_size": 15
     },
     "data_path": "ipc.msg",
     "page_size": 15,
     "refresh_ms": 15000,
     "server_page": true,
     "total_path": "ipc.matched",
     "columns": [
      {
       "key": "id",
       "label": "ID",
       "width": 80,
       "format": "mono"
      },
      {
       "key": "key",
       "label": "key",
       "width": 110,
       "format": "mono"
      },
      {
       "key": "owner",
       "label": "属主",
       "width": 100
      },
      {
       "key": "perms",
       "label": "权限",
       "width": 90,
       "format": "mono"
      },
      {
       "key": "used",
       "label": "已用",
       "width": 90
      },
      {
       "key": "msgs",
       "label": "消息数",
       "width": 90
      }
     ],
     "hide_empty_columns": true,
     "empty": "没有 消息队列 MSG"
    },
    {
     "id": "net-ipc-sem",
     "type": "table",
     "title": "信号量 SEM",
     "sub": "System V 信号量集合",
     "load": "snapshot",
     "load_params": {
      "scope": "ipc",
      "ipc_kind": "sem",
      "page_size": 15
     },
     "data_path": "ipc.sem",
     "page_size": 15,
     "refresh_ms": 15000,
     "server_page": true,
     "total_path": "ipc.matched",
     "columns": [
      {
       "key": "id",
       "label": "ID",
       "width": 80,
       "format": "mono"
      },
      {
       "key": "key",
       "label": "key",
       "width": 110,
       "format": "mono"
      },
      {
       "key": "owner",
       "label": "属主",
       "width": 100
      },
      {
       "key": "perms",
       "label": "权限",
       "width": 90,
       "format": "mono"
      },
      {
       "key": "nsems",
       "label": "信号量数",
       "width": 100
      }
     ],
     "hide_empty_columns": true,
     "empty": "没有 信号量 SEM"
    },
    {
     "id": "net-ipc-posix",
     "type": "table",
     "title": "POSIX",
     "sub": "POSIX 共享内存与消息队列",
     "load": "snapshot",
     "load_params": {
      "scope": "ipc",
      "ipc_kind": "posix",
      "page_size": 15
     },
     "data_path": "ipc.posix",
     "page_size": 15,
     "refresh_ms": 15000,
     "server_page": true,
     "total_path": "ipc.matched",
     "columns": [
      {
       "key": "name",
       "label": "名称",
       "min_width": 240,
       "format": "mono"
      },
      {
       "key": "owner",
       "label": "属主",
       "width": 100
      },
      {
       "key": "perms",
       "label": "权限",
       "width": 90,
       "format": "mono"
      },
      {
       "key": "size",
       "label": "大小",
       "width": 100
      },
      {
       "key": "mtime_ms",
       "label": "修改时间",
       "width": 150
      }
     ],
     "hide_empty_columns": true,
     "empty": "没有 POSIX"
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

// 网络快照插件（sysinfo-net）。
//
// TCP/UDP/UNIX/IPC 的采集与 IPC 30s 缓存都搬到这里：IPC 要 fork 三次 lsipc，
// 缓存放插件里，agent 核心只转发 op，不再链接 net_service.cpp。
#include "net_service.hpp"
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"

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
 "schema_version": 3,
 "order": 80,
 "category": "快照",
 "title": "网络",
 "nav": [
  {
   "id": "net",
   "label": "连接",
   "cards": [
    {
     "id": "net-sum",
     "type": "kv",
     "title": "连接统计",
     "sub": "按协议计数，随下方连接表刷新；点连接行看完整地址、进程与 inode",
     "load": "snapshot",
     "load_params": {
      "scope": "all",
      "proc": false
     },
     "columns": 5,
     "span": 2,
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
     ],
     "region": "top"
    },
    {
     "id": "net-conn",
     "type": "table",
     "title": "连接",
     "sub": "默认只看监听中的连接；点行看详情；需要看已建立/关闭的连点「连接范围 → 全部」",
     "load": "snapshot",
     "page_size": 10,
     "refresh_ms": 8000,
     "server_page": true,
     "default_variant": "tcp",
     "hide_empty_columns": true,
     "filter": {
      "key": "listen",
      "placeholder": "连接范围",
      "default": true,
      "options": [
       {
        "label": "仅监听",
        "value": true
       },
       {
        "label": "全部",
        "value": false
       }
      ]
     },
     "search": {
      "server": true,
      "placeholder": "地址 / 端口 / 进程",
      "key": "q"
     },
     "columns": [
      {
       "key": "local_addr",
       "label": "本地地址",
       "format": "mono",
       "min_width": 260,
       "phone_width": 160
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
     "variants": [
      {
       "key": "tcp",
       "label": "TCP",
       "load_params": {
        "scope": "tcp",
        "page_size": 10
       },
       "data_path": "tcp.entries",
       "columns": [
        {
         "key": "local_addr",
         "label": "本地地址",
         "format": "mono",
         "min_width": 260,
         "phone_width": 160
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
         "hide_if_empty": true,
         "min_width": 140
        },
        {
         "key": "pid",
         "label": "PID",
         "hide_if_empty": true,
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
       "total_path": "tcp.matched",
       "empty": "没有 TCP 连接",
       "sort_map": {
        "local_addr": "local_addr",
        "local_port": "local_port",
        "state": "state",
        "comm": "comm",
        "pid": "pid"
       },
       "sub": "默认只看监听中的端口；可点表头排序"
      },
      {
       "key": "udp",
       "label": "UDP",
       "load_params": {
        "scope": "udp",
        "page_size": 10
       },
       "data_path": "udp.entries",
       "columns": [
        {
         "key": "local_addr",
         "label": "本地地址",
         "format": "mono",
         "min_width": 230,
         "phone_width": 160
        },
        {
         "key": "local_port",
         "label": "端口",
         "width": 90
        },
        {
         "key": "remote_addr",
         "label": "远端地址",
         "width": 200,
         "format": "mono",
         "phone_width": 150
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
         "hide_if_empty": true,
         "width": 80
        },
        {
         "key": "comm",
         "label": "进程",
         "hide_if_empty": true,
         "min_width": 140
        }
       ],
       "total_path": "udp.matched",
       "sort_map": {
        "local_addr": "local_addr",
        "local_port": "local_port",
        "state": "state",
        "pid": "pid",
        "comm": "comm"
       },
       "empty": "没有 UDP 套接字",
       "sub": "无连接协议，状态多为 UNCONN"
      },
      {
       "key": "unix",
       "label": "UNIX",
       "load_params": {
        "scope": "unix",
        "page_size": 10
       },
       "data_path": "unix.entries",
       "columns": [
        {
         "key": "path",
         "label": "路径",
         "min_width": 260,
         "format": "mono",
         "phone_width": 200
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
         "hide_if_empty": true,
         "width": 80
        },
        {
         "key": "comm",
         "label": "进程",
         "hide_if_empty": true,
         "min_width": 140
        }
       ],
       "total_path": "unix.matched",
       "sort_map": {
        "path": "path",
        "type": "type",
        "state": "state",
        "inode": "inode",
        "pid": "pid",
        "comm": "comm"
       },
       "empty": "没有 UNIX 套接字",
       "sub": "按路径/状态/进程排序"
      }
     ],
     "row_detail": {
      "label": "详情",
      "title": "连接 $row.local_addr:$row.local_port",
      "fields": [
       {
        "label": "本地地址",
        "key": "local_addr",
        "format": "mono"
       },
       {
        "label": "本地端口",
        "key": "local_port"
       },
       {
        "label": "远端地址",
        "key": "remote_addr",
        "format": "mono"
       },
       {
        "label": "远端端口",
        "key": "remote_port"
       },
       {
        "label": "状态",
        "key": "state"
       },
       {
        "label": "进程",
        "key": "comm"
       },
       {
        "label": "PID",
        "key": "pid"
       },
       {
        "label": "路径",
        "key": "path",
        "format": "mono"
       },
       {
        "label": "类型",
        "key": "type"
       },
       {
        "label": "inode",
        "key": "inode",
        "format": "mono"
       }
      ]
     }
    },
    {
     "id": "net-ipc",
     "type": "table",
     "title": "IPC",
     "sub": "System V 与 POSIX 的共享内存、消息队列、信号量",
     "load": "snapshot",
     "page_size": 10,
     "refresh_ms": 15000,
     "server_page": true,
     "default_variant": "shm",
     "hide_empty_columns": true,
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
       "format": "mono",
       "width": 110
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
      },
      {
       "key": "__fill",
       "label": "",
       "filler": true,
       "sortable": false
      }
     ],
     "variants": [
      {
       "key": "shm",
       "label": "SHM",
       "load_params": {
        "scope": "ipc",
        "ipc_kind": "shm",
        "page_size": 10
       },
       "data_path": "ipc.shm",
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
         "format": "mono",
         "width": 110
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
        },
        {
         "key": "__fill",
         "label": "",
         "filler": true,
         "sortable": false
        }
       ],
       "total_path": "ipc.matched",
       "empty": "没有共享内存段",
       "sub": "System V 共享内存段"
      },
      {
       "key": "msg",
       "label": "MSG",
       "load_params": {
        "scope": "ipc",
        "ipc_kind": "msg",
        "page_size": 10
       },
       "data_path": "ipc.msg",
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
         "format": "mono",
         "width": 110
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
        },
        {
         "key": "__fill",
         "label": "",
         "filler": true,
         "sortable": false
        }
       ],
       "total_path": "ipc.matched",
       "empty": "没有消息队列",
       "sub": "System V 消息队列"
      },
      {
       "key": "sem",
       "label": "SEM",
       "load_params": {
        "scope": "ipc",
        "ipc_kind": "sem",
        "page_size": 10
       },
       "data_path": "ipc.sem",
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
         "format": "mono",
         "width": 110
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
        },
        {
         "key": "__fill",
         "label": "",
         "filler": true,
         "sortable": false
        }
       ],
       "total_path": "ipc.matched",
       "empty": "没有信号量",
       "sub": "System V 信号量集合"
      },
      {
       "key": "posix",
       "label": "POSIX",
       "load_params": {
        "scope": "ipc",
        "ipc_kind": "posix",
        "page_size": 10
       },
       "data_path": "ipc.posix",
       "columns": [
        {
         "key": "name",
         "label": "名称",
         "format": "mono",
         "width": 260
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
        },
        {
         "key": "__fill",
         "label": "",
         "filler": true,
         "sortable": false
        }
       ],
       "total_path": "ipc.matched",
       "empty": "没有 POSIX 对象",
       "sub": "POSIX 共享内存与消息队列"
      }
     ]
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysinfo_net::id,
        rt_plugin_meta_sysinfo_net::name,
        rt_plugin_meta_sysinfo_net::version,
        rt_plugin_meta_sysinfo_net::description,
    kUi,
    kOps,
    rt_plugin_meta_sysinfo_net::arch,
    nullptr,
    rt_plugin_meta_sysinfo_net::default_enabled,
    __DATE__,
    rt_plugin_meta_sysinfo_net::kind,
    rt_plugin_meta_sysinfo_net::host_min,
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

static json runPlugin(const std::string& name, const json& p) {
    if (name == "snapshot") {
        std::string body = snapshotJson(p);
        json data = json::parse(body, nullptr, false);
        if (!data.is_object()) data = json{{"error", "网络快照返回异常"}};
        return data.contains("error") ? json{{"ok", false}, {"error", data["error"]}}
                                      : json{{"ok", true}, {"data", data}};
    }
    return json{{"ok", false}, {"error", "不支持的操作: " + name}};
}

RT_PLUGIN_INVOKE(runPlugin, "网络快照返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"

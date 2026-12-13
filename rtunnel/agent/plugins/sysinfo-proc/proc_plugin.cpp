// 进程快照插件（sysinfo-proc）。
//
// 进程列表要双采样 /proc 算 CPU%，缓存和 30s 预热也放在插件里：agent 核心只
// 按 op 转发，不再链接 proc_service.cpp。relay 的 PROC_REQ、本地页的
// /api/v1/procs 和插件页的 schema 调用都落到这里。
#include "proc_service.hpp"
#include "rt_plugin.h"

#include "cpputil/json.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

using nlohmann::json;

namespace {

const rt_host_api* g_host = nullptr;

// 采样缓存：列表请求与预热共用。调用方在 agent 的查询线程上串行执行，
// 但 ABI 允许并发调用，这里仍然加锁。
std::mutex g_cache_mu;
rtproc::Snapshot g_cache;
bool g_has_cache = false;

uint64_t nowMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// 取一页进程列表：缓存命中直接渲染，否则单次采样（有 1s 以上的旧快照时
// 用两次快照的间隔算 CPU%，既不把本次扫描开销算成 agent 的 CPU，也省掉等待）。
std::string listJson(const json& rj) {
    rtproc::Options opt;
    opt.sort = rj.value("sort", std::string("cpu"));
    opt.dir = rj.value("dir", 0);
    opt.q = rj.value("q", std::string());
    opt.kernel = rj.value("kernel", false);
    opt.page = rj.value("page", 1);
    opt.page_size = rj.value("page_size", 10);
    bool force = rj.value("refresh", false);

    uint64_t now = nowMs();
    if (!force) {
        rtproc::Snapshot snap;
        bool hit = false;
        {
            std::lock_guard<std::mutex> lk(g_cache_mu);
            if (g_has_cache && g_cache.ts && now >= g_cache.ts && now - g_cache.ts <= 35000) {
                snap = g_cache;
                hit = true;
            }
        }
        if (hit) {
            json out = rtproc::render(snap, opt, now - snap.ts);
            out["op"] = "list";
            return out.dump();
        }
    }

    rtproc::Snapshot prev;
    bool diff = false;
    {
        std::lock_guard<std::mutex> lk(g_cache_mu);
        if (g_has_cache && g_cache.ts && now > g_cache.ts && now - g_cache.ts >= 1000 &&
            now - g_cache.ts <= 35000) {
            prev = g_cache;
            diff = true;
        }
    }

    rtproc::Snapshot snap;
    std::string err;
    json out;
    bool ok = diff ? rtproc::sample(snap, err, 0) : rtproc::sample(snap, err);
    if (ok) {
        if (diff) rtproc::diffCpu(snap, prev);
        out = rtproc::render(snap, opt, 0);
        {
            std::lock_guard<std::mutex> lk(g_cache_mu);
            g_cache = std::move(snap);
            g_has_cache = true;
        }
    }
    else {
        out = json::object();
        out["error"] = err;
    }
    out["op"] = "list";
    return out.dump();
}

// 预热：只采样进缓存，不渲染、不回大结果。页面打开期间每 30s 一次。
std::string warmJson() {
    rtproc::Snapshot snap;
    std::string err;
    if (!rtproc::sample(snap, err)) {
        return json{{"ok", false}, {"error", err}}.dump();
    }
    {
        std::lock_guard<std::mutex> lk(g_cache_mu);
        g_cache = std::move(snap);
        g_has_cache = true;
    }
    return json{{"ok", true}}.dump();
}

std::string detailJson(const json& p) {
    int pid = p.value("pid", 0);
    if (pid <= 0) return json{{"ok", false}, {"error", "缺少 pid"}}.dump();
    std::string err;
    json out = rtproc::detail(pid, err);
    out["op"] = "detail";
    if (!err.empty()) out["error"] = err;
    return out.dump();
}

const char* kOps = R"JSON([
 {"name":"list","title":"进程列表","write":false},
 {"name":"detail","title":"进程详情","write":false},
 {"name":"warm","title":"预热采样","write":false}
])JSON";

const char* kUi = R"JSON({
 "schema_version": 1,
 "order": 70,
 "category": "快照",
 "title": "进程快照",
 "nav": [
  {
   "id": "proc",
   "label": "进程",
   "cards": [
    {
     "id": "proc-sum",
     "type": "kv",
     "title": "系统负载",
     "load": "list",
     "load_params": {
      "page": 1,
      "page_size": 1
     },
     "columns": 2,
     "items": [
      {
       "label": "进程总数",
       "key": "summary.total"
      },
      {
       "label": "运行中",
       "key": "summary.running"
      },
      {
       "label": "睡眠",
       "key": "summary.sleeping"
      },
      {
       "label": "线程",
       "key": "summary.threads"
      },
      {
       "label": "僵尸",
       "key": "summary.zombie"
      },
      {
       "label": "内存已用",
       "key": "summary.mem_used_kb",
       "format": "kbytes"
      },
      {
       "label": "内存总量",
       "key": "summary.mem_total_kb",
       "format": "kbytes"
      },
      {
       "label": "负载 1 分钟",
       "key": "summary.load1"
      },
      {
       "label": "负载 5 分钟",
       "key": "summary.load5"
      },
      {
       "label": "负载 15 分钟",
       "key": "summary.load15"
      },
      {
       "label": "开机时长",
       "key": "summary.uptime_sec",
       "format": "duration"
      }
     ]
    },
    {
     "id": "proc-rows",
     "type": "table",
     "title": "进程列表",
     "load": "list",
     "load_params": {
      "sort": "cpu",
      "dir": -1,
      "page_size": 15
     },
     "data_path": "entries",
     "page_size": 15,
     "columns": [
      {
       "key": "pid",
       "label": "PID",
       "width": 90,
       "align": "right"
      },
      {
       "key": "user",
       "label": "用户",
       "width": 110,
       "phone_width": 90,
       "phone_hide": true
      },
      {
       "key": "state",
       "label": "状态",
       "width": 80,
       "format": "tag",
       "map": {
        "R": "运行",
        "S": "睡眠",
        "D": "等待",
        "Z": "僵尸",
        "T": "停止",
        "I": "空闲",
        "X": "结束",
        "t": "跟踪"
       }
      },
      {
       "key": "comm",
       "label": "名称",
       "min_width": 150,
       "format": "mono",
       "phone_width": 120
      },
      {
       "key": "cpu_pct",
       "label": "CPU",
       "width": 90,
       "format": "percent"
      },
      {
       "key": "rss_kb",
       "label": "内存",
       "width": 110,
       "format": "kbytes"
      },
      {
       "key": "threads",
       "label": "线程",
       "width": 80,
       "align": "right"
      },
      {
       "key": "start_ms",
       "label": "启动时间",
       "width": 160,
       "format": "time_ms",
       "phone_hide": true
      }
     ],
     "sub": "按 CPU 默认排序；行内可控信号（由 sysop-proc 执行）",
     "empty": "没有匹配的进程",
     "search": {
      "server": true,
      "placeholder": "进程名 / 用户 / 命令行",
      "key": "q"
     },
     "server_page": true,
     "total_path": "matched",
     "default_sort": {
      "prop": "cpu_pct",
      "order": "descending"
     },
     "sort_map": {
      "pid": "pid",
      "user": "user",
      "comm": "comm",
      "cpu_pct": "cpu",
      "rss_kb": "mem",
      "threads": "threads",
      "state": "state",
      "start_ms": "start"
     },
     "actions": [
      {
       "label": "结束",
       "op": "proc_signal",
       "plugin": "sysop-proc",
       "write": true,
       "params": {
        "pid": "$row.pid",
        "signal": 15
       },
       "danger": true,
       "confirm": "$row.comm（PID $row.pid）将收到 SIGTERM。"
      },
      {
       "label": "强杀",
       "op": "proc_signal",
       "plugin": "sysop-proc",
       "write": true,
       "params": {
        "pid": "$row.pid",
        "signal": 9
       },
       "danger": true,
       "confirm": "$row.comm（PID $row.pid）将被立即强杀，SIGKILL 无法被捕获。"
      },
      {
       "label": "暂停",
       "op": "proc_signal",
       "plugin": "sysop-proc",
       "write": true,
       "params": {
        "pid": "$row.pid",
        "signal": 19
       },
       "confirm": "$row.comm（PID $row.pid）将被暂停。"
      },
      {
       "label": "继续",
       "op": "proc_signal",
       "plugin": "sysop-proc",
       "write": true,
       "params": {
        "pid": "$row.pid",
        "signal": 18
       }
      }
     ],
     "action_width": 250
    },
    {
     "id": "proc-detail",
     "type": "form",
     "title": "进程详情",
     "sub": "输 PID 查看命令行、工作目录、线程与内存占用",
     "fields": [
      {
       "key": "pid",
       "label": "PID",
       "type": "number",
       "required": true,
       "min": 1,
       "placeholder": "1234"
      }
     ],
     "submit": "detail",
     "submit_text": "查看",
     "show_result": true,
     "result_title": "详情"
    },
    {
     "id": "proc-signal",
     "type": "form",
     "title": "自定义信号",
     "sub": "列表里没有的动作在这里发；由 sysop-proc 执行",
     "fields": [
      {
       "key": "pid",
       "label": "PID",
       "type": "number",
       "required": true,
       "placeholder": "1234"
      },
      {
       "key": "signal",
       "label": "信号",
       "type": "select",
       "required": true,
       "default": 15,
       "options": [
        {
         "label": "HUP (1)",
         "value": 1
        },
        {
         "label": "INT (2)",
         "value": 2
        },
        {
         "label": "KILL (9)",
         "value": 9
        },
        {
         "label": "USR1 (10)",
         "value": 10
        },
        {
         "label": "USR2 (12)",
         "value": 12
        },
        {
         "label": "TERM (15)",
         "value": 15
        },
        {
         "label": "CONT (18)",
         "value": 18
        },
        {
         "label": "STOP (19)",
         "value": 19
        }
       ]
      }
     ],
     "submit": "proc_signal",
     "submit_plugin": "sysop-proc",
     "write": true,
     "submit_text": "发送",
     "confirm": "信号会立即作用于 PID $form.pid。"
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysinfo-proc",
    "进程快照",
    "1.2.7",
    "进程列表、详情、信号与 CPU 采样缓存",
    kUi,
    kOps,
    "all",
    nullptr,
    1,
    __DATE__,
};

char* dupJson(const json& j) {
    std::string body = j.dump();
    char* s = (char*)malloc(body.size() + 1);
    if (!s) return nullptr;
    memcpy(s, body.data(), body.size());
    s[body.size()] = '\0';
    return s;
}

} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_host = host;
    return 0;
}

__attribute__((visibility("default"))) char* rt_plugin_invoke(const char* op, const char* params_json) {
    json p = params_json ? json::parse(params_json, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    std::string name = op ? op : "";
    std::string out;
    if (name == "list") out = listJson(p);
    else if (name == "detail") out = detailJson(p);
    else if (name == "warm") out = warmJson();
    else out = json{{"ok", false}, {"error", "不支持的操作: " + name}}.dump();
    json parsed = json::parse(out, nullptr, false);
    if (!parsed.is_object()) parsed = json{{"error", "进程快照返回异常"}};
    // 统一信封：宿主/前端都按 {ok, data} 取数，和系统运维插件保持一致。
    json env = parsed.contains("error") ? json{{"ok", false}, {"error", parsed["error"]}}
                                         : json{{"ok", true}, {"data", parsed}};
    return dupJson(env);
}

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"

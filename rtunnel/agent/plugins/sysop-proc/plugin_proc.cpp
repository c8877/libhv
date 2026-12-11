// 进程与诊断插件（sysop-proc）：包装 sysop_proc.cpp 的实现。
//
// 一个插件只负责一组 op，安装/卸载/重载互不影响；ABI 与调用约定见
// agent/plugin/rt_plugin.h，界面由 ui_json 描述。
#include "rt_plugin.h"
#include "sysop_groups.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

using nlohmann::json;

namespace {

const char* kOps = R"JSON([
 {
  "name": "proc_list",
  "title": "进程列表",
  "write": false,
  "timeout_ms": 20000
 },
 {
  "name": "diag",
  "title": "诊断命令",
  "write": false,
  "timeout_ms": 20000
 },
 {
  "name": "strace",
  "title": "strace 跟踪",
  "write": false,
  "timeout_ms": 24000
 },
 {
  "name": "proc_signal",
  "title": "进程信号",
  "write": true
 }
])JSON";

const char* kUi = R"JSON({
 "title": "进程与诊断",
 "nav": [
  {
   "id": "proc",
   "label": "进程",
   "cards": [
    {
     "id": "proc-list",
     "type": "table",
     "title": "进程",
     "sub": "行内发信号；列表每 5 秒刷新",
     "load": "proc_list",
     "data_path": "rows",
     "page_size": 15,
     "refresh_ms": 5000,
     "action_width": 260,
     "columns": [
      {
       "key": "pid",
       "label": "PID",
       "width": 80,
       "format": "mono"
      },
      {
       "key": "comm",
       "label": "进程",
       "width": 150
      },
      {
       "key": "user",
       "label": "用户",
       "width": 110
      },
      {
       "key": "state",
       "label": "状态",
       "width": 70
      },
      {
       "key": "rss_kb",
       "label": "内存",
       "width": 100,
       "format": "kbytes"
      }
     ],
     "actions": [
      {
       "label": "结束",
       "op": "proc_signal",
       "params": {
        "pid": "$row.pid",
        "signal": 15
       },
       "danger": true,
       "confirm": "向该进程发送 SIGTERM？"
      },
      {
       "label": "强杀",
       "op": "proc_signal",
       "params": {
        "pid": "$row.pid",
        "signal": 9
       },
       "danger": true,
       "confirm": "SIGKILL 无法被捕获，确认强杀？"
      },
      {
       "label": "暂停",
       "op": "proc_signal",
       "params": {
        "pid": "$row.pid",
        "signal": 19
       },
       "confirm": "发送 SIGSTOP 暂停该进程？"
      },
      {
       "label": "继续",
       "op": "proc_signal",
       "params": {
        "pid": "$row.pid",
        "signal": 18
       }
      }
     ],
     "empty": "没有可见进程"
    },
    {
     "id": "proc-signal",
     "type": "form",
     "title": "自定义信号",
     "sub": "列表里没有的动作在这里发",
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
     "submit_text": "发送",
     "confirm": "信号会立即作用于目标进程，继续？"
    }
   ]
  },
  {
   "id": "diag",
   "label": "系统诊断",
   "cards": [
    {
     "id": "diag-form",
     "type": "form",
     "title": "执行诊断",
     "sub": "白名单命令，不经过 shell；结果直接显示在下方",
     "fields": [
      {
       "key": "cmd",
       "label": "诊断项",
       "type": "select",
       "required": true,
       "options": [
        {
         "label": "系统概览",
         "value": "sysinfo"
        },
        {
         "label": "uname -a",
         "value": "uname"
        },
        {
         "label": "uptime",
         "value": "uptime"
        },
        {
         "label": "free",
         "value": "free"
        },
        {
         "label": "df -h",
         "value": "df"
        },
        {
         "label": "df -i",
         "value": "df_inode"
        },
        {
         "label": "/proc/meminfo",
         "value": "meminfo"
        },
        {
         "label": "/proc/cpuinfo",
         "value": "cpuinfo"
        },
        {
         "label": "/proc/mounts",
         "value": "mounts"
        },
        {
         "label": "dmesg",
         "value": "dmesg"
        },
        {
         "label": "journal",
         "value": "journal"
        }
       ],
       "default": "sysinfo"
      },
      {
       "key": "lines",
       "label": "行数",
       "type": "number",
       "min": 10,
       "max": 2000
      },
      {
       "key": "pattern",
       "label": "过滤",
       "placeholder": "可选关键字"
      }
     ],
     "submit": "diag",
     "submit_text": "执行",
     "show_result": true,
     "result_key": "text",
     "result_title": "诊断输出",
     "result_meta": [
      {
       "label": "命令",
       "key": "cmd"
      },
      {
       "label": "退出码",
       "key": "exit_code"
      }
     ]
    }
   ]
  },
  {
   "id": "strace",
   "label": "strace",
   "cards": [
    {
     "id": "strace-form",
     "type": "form",
     "title": "跟踪进程",
     "sub": "附加到已有进程；结果直接显示在下方",
     "fields": [
      {
       "key": "pid",
       "label": "PID",
       "type": "number",
       "required": true
      },
      {
       "key": "secs",
       "label": "时长（秒）",
       "type": "number",
       "min": 1,
       "max": 15
      }
     ],
     "submit": "strace",
     "submit_text": "开始跟踪",
     "confirm": "strace 会显著拖慢目标进程，确认继续？",
     "show_result": true,
     "result_key": "lines",
     "result_title": "系统调用",
     "result_meta": [
      {
       "label": "PID",
       "key": "pid"
      },
      {
       "label": "行数",
       "key": "total_lines"
      }
     ]
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-proc",
    "进程与诊断",
    "1.2.2",
    "进程列表与信号、诊断命令、strace",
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
    json out = rtsysop::runGroupProc(name, p);
    if (!out.is_object()) out = json{{"ok", false}, {"error", "进程与诊断返回异常"}};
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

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
 "schema_version": 1,
 "order": 20,
 "category": "运维",
 "title": "诊断与跟踪",
 "nav": [
  {
   "id": "diag",
   "label": "诊断",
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
         "label": "timedatectl",
         "value": "timedate"
        },
        {
         "label": "systemctl --failed",
         "value": "units_failed"
        },
        {
         "label": "运行中的 service",
         "value": "units_running"
        },
        {
         "label": "内核模块（lsmod）",
         "value": "modules"
        },
        {
         "label": "内核启动参数",
         "value": "cmdline"
        },
        {
         "label": "内核 taint 标记",
         "value": "kernel_taint"
        },
        {
         "label": "dmesg（可按关键字过滤）",
         "value": "dmesg"
        },
        {
         "label": "journalctl 最近日志",
         "value": "journal"
        },
        {
         "label": "中断统计",
         "value": "interrupts"
        },
        {
         "label": "软中断",
         "value": "softirqs"
        },
        {
         "label": "温区与风扇",
         "value": "thermal"
        },
        {
         "label": "lm-sensors",
         "value": "sensors"
        },
        {
         "label": "进程列表（ps）",
         "value": "ps"
        },
        {
         "label": "top 快照",
         "value": "top"
        },
        {
         "label": "vmstat",
         "value": "vmstat"
        },
        {
         "label": "磁盘占用（df -h）",
         "value": "df"
        },
        {
         "label": "inode 占用（df -i）",
         "value": "df_inode"
        },
        {
         "label": "块设备（lsblk）",
         "value": "lsblk"
        },
        {
         "label": "挂载表",
         "value": "mounts"
        },
        {
         "label": "磁盘 IO（iostat）",
         "value": "iostat"
        },
        {
         "label": "监听端口",
         "value": "sockets"
        },
        {
         "label": "域名解析测试",
         "value": "dns"
        },
        {
         "label": "路由追踪",
         "value": "traceroute"
        },
        {
         "label": "网卡驱动与统计（ethtool）",
         "value": "ethtool"
        },
        {
         "label": "无线接口（iw dev）",
         "value": "iw"
        },
        {
         "label": "PCI 设备",
         "value": "lspci"
        },
        {
         "label": "USB 设备",
         "value": "lsusb"
        },
        {
         "label": "CPU 信息",
         "value": "cpuinfo"
        },
        {
         "label": "内存信息",
         "value": "meminfo"
        },
        {
         "label": "内存与交换（free）",
         "value": "free"
        }
       ],
       "default": "sysinfo"
      },
      {
       "key": "host",
       "label": "目标",
       "placeholder": "IP 或域名",
       "show_if": {
        "field": "cmd",
        "in": [
         "dns",
         "traceroute"
        ]
       }
      },
      {
       "key": "ifname",
       "label": "接口",
       "placeholder": "eth0",
       "show_if": {
        "field": "cmd",
        "equals": "ethtool"
       }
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
       "placeholder": "可选关键字",
       "ai_skip": true
      }
     ],
     "submit": "diag",
     "submit_text": "执行",
     "ai_form": "sysop.diag.diag_cmd",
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
    },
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
       "key": "seconds",
       "label": "时长（秒）",
       "type": "number",
       "min": 1,
       "max": 20
      },
      {
       "key": "lines",
       "label": "行数",
       "type": "number",
       "min": 20,
       "max": 800,
       "placeholder": "200"
      },
      {
       "key": "filter",
       "label": "syscall",
       "placeholder": "如 openat,read，留空=全部"
      }
     ],
     "submit": "strace",
     "submit_text": "开始跟踪",
     "ai_form": "sysop.diag.strace",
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
    "诊断与跟踪",
    "1.3.4",
    "诊断命令与 strace；进程表已并入「进程快照」",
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

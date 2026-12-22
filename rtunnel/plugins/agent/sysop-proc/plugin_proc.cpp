// 进程与诊断插件（sysop-proc）：包装 sysop_proc.cpp 的实现。
//
// 一个插件只负责一组 op，安装/卸载/重载互不影响；ABI 与调用约定见
// agent/plugin/rt_plugin.h，界面由 ui_json 描述。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"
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
 "schema_version": 3,
 "order": 20,
 "category": "运维",
 "title": "诊断",
 "nav": [
  {
   "id": "diag",
   "label": "诊断",
   "cards": [
    {
     "id": "diag-console",
     "type": "console",
     "title": "诊断工具台",
     "region": "top",
     "sub": "白名单命令，不经 shell；点常用预设或选诊断项后执行，输出在下方控制台",
     "fields": [
      {
       "key": "cmd",
       "label": "诊断项",
       "type": "select",
       "required": true,
       "default": "sysinfo",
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
       ]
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
       "max": 2000,
       "default": 200
      },
      {
       "key": "pattern",
       "label": "过滤",
       "placeholder": "可选关键字",
       "ai_skip": true
      }
     ],
     "presets_label": "常用",
     "presets": [
      {
       "label": "系统概览",
       "set": {
        "cmd": "sysinfo"
       }
      },
      {
       "label": "内核日志",
       "set": {
        "cmd": "dmesg",
        "pattern": ""
       }
      },
      {
       "label": "最近日志",
       "set": {
        "cmd": "journal"
       }
      },
      {
       "label": "磁盘占用",
       "set": {
        "cmd": "df"
       }
      },
      {
       "label": "监听端口",
       "set": {
        "cmd": "sockets"
       }
      },
      {
       "label": "进程列表",
       "set": {
        "cmd": "ps"
       }
      },
      {
       "label": "内存与交换",
       "set": {
        "cmd": "free"
       }
      },
      {
       "label": "中断统计",
       "set": {
        "cmd": "interrupts"
       }
      },
      {
       "label": "内核模块",
       "set": {
        "cmd": "modules"
       }
      }
     ],
     "submit": "diag",
     "submit_text": "执行",
     "ai_form": "sysop.diag.diag_cmd",
     "result_title": "诊断输出",
     "result_path": "text",
     "result_meta": [
      {
       "label": "命令",
       "key": "cmd"
      },
      {
       "label": "退出码",
       "key": "exit_code"
      }
     ],
     "empty": "还没有执行诊断"
    },
    {
     "id": "strace-console",
     "type": "console",
     "title": "strace 跟踪",
     "region": "top",
     "sub": "附加到已有进程；按秒数自动结束。PID 可在「进程」插件里查看",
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
       "max": 20,
       "default": 5
      },
      {
       "key": "lines",
       "label": "行数",
       "type": "number",
       "min": 20,
       "max": 800,
       "default": 200,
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
     "result_title": "系统调用",
     "result_path": "lines",
     "result_meta": [
      {
       "label": "PID",
       "key": "pid"
      },
      {
       "label": "行数",
       "key": "total_lines"
      }
     ],
     "empty": "还没有跟踪结果"
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysop_proc::id,
        rt_plugin_meta_sysop_proc::name,
        rt_plugin_meta_sysop_proc::version,
        rt_plugin_meta_sysop_proc::description,
    kUi,
    kOps,
    rt_plugin_meta_sysop_proc::arch,
    nullptr,
    rt_plugin_meta_sysop_proc::default_enabled,
    __DATE__,
    rt_plugin_meta_sysop_proc::kind,
    rt_plugin_meta_sysop_proc::host_min,
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    rtsysop::pluginInitHost(host);
    return 0;
}

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

RT_PLUGIN_INVOKE(rtsysop::runGroupProc, "进程与诊断返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"

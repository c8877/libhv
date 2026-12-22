// 主机与系统插件（sysop-host）：包装 sysop_host.cpp 的实现。
//
// 一个插件只负责一组 op，安装/卸载/重载互不影响；ABI 与调用约定见
// agent/plugin/rt_plugin.h，界面由 ui_json 描述。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"
#include "sysop_groups.hpp"

#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <string>

using nlohmann::json;

namespace {

const char* kOps = R"JSON([
 {
  "name": "info",
  "title": "能力信息",
  "write": false
 },
 {
  "name": "host",
  "title": "主机信息",
  "write": false
 },
 {
  "name": "host_set",
  "title": "修改主机名",
  "write": true
 },
 {
  "name": "time_set",
  "title": "设置时间",
  "write": true
 },
 {
  "name": "limits",
  "title": "资源限制",
  "write": false
 },
 {
  "name": "rlimit_set",
  "title": "调整 rlimit",
  "write": true
 },
 {
  "name": "coredump",
  "title": "崩溃转储",
  "write": false
 },
 {
  "name": "core_set",
  "title": "修改 core 配置",
  "write": true
 },
 {
  "name": "rtc",
  "title": "RTC 时钟",
  "write": false
 },
 {
  "name": "rtc_sync",
  "title": "同步 RTC",
  "write": true
 }
])JSON";

const char* kUi = R"JSON({
 "schema_version": 3,
 "order": 10,
 "category": "运维",
 "title": "系统",
 "nav": [
  {
   "id": "host",
   "label": "系统",
   "cards": [
    {
     "id": "host-stats",
     "type": "kv",
     "title": "系统概览",
     "region": "top",
     "sub": "主机名/系统/内核/时区/RTC；手动刷新，不自动轮询",
     "load": "host",
     "columns": 2,
     "items": [
      {
       "label": "主机名",
       "key": "hostname",
       "format": "mono"
      },
      {
       "label": "系统",
       "key": "os"
      },
      {
       "label": "内核",
       "key": "kernel",
       "format": "mono"
      },
      {
       "label": "架构",
       "key": "arch"
      },
      {
       "label": "运行时长",
       "key": "uptime_sec",
       "format": "duration"
      },
      {
       "label": "时区",
       "key": "timezone"
      },
      {
       "label": "NTP 同步",
       "key": "ntp_synced",
       "format": "bool"
      },
      {
       "label": "RTC",
       "key": "rtc.date",
       "format": "mono"
      }
     ]
    },
    {
     "id": "host-set",
     "type": "form",
     "title": "修改主机名",
     "display": "drawer",
     "trigger": "修改主机名",
     "sub": "写入 /etc/hostname 并立即生效",
     "load": "host",
     "default_from": {
      "hostname": "hostname"
     },
     "fields": [
      {
       "key": "hostname",
       "label": "主机名",
       "required": true,
       "placeholder": "board-01",
       "hint": "当前主机名会预填，修改后立即生效"
      }
     ],
     "submit": "host_set",
     "submit_text": "保存",
     "confirm": "可能影响依赖主机名的服务。"
    },
    {
     "id": "time-set",
     "type": "form",
     "title": "设置时间",
     "display": "drawer",
     "trigger": "设置时间",
     "sub": "写入系统时间；NTP 开启时会被纠正",
     "load": "host",
     "default_from": {
      "epoch": "now"
     },
     "fields": [
      {
       "key": "epoch",
       "label": "Unix 时间戳",
       "type": "number",
       "required": true,
       "hint": "已预填设备当前时间戳，可直接微调"
      }
     ],
     "submit": "time_set",
     "submit_text": "设置",
     "confirm": "会立即改变系统时间，影响日志顺序与证书校验。",
     "danger": true
    },
    {
     "id": "rtc-kv",
     "type": "kv",
     "title": "RTC 状态",
     "sub": "硬件时钟设备、时间与闹钟；手动刷新",
     "load": "rtc",
     "columns": 3,
     "items": [
      {
       "label": "设备",
       "key": "name",
       "format": "mono"
      },
      {
       "label": "日期",
       "key": "date"
      },
      {
       "label": "时间",
       "key": "time",
       "format": "mono"
      },
      {
       "label": "时间戳",
       "key": "since_epoch",
       "format": "mono"
      },
      {
       "label": "唤醒闹钟",
       "key": "wakealarm"
      }
     ]
    },
    {
     "id": "rtc-actions",
     "type": "actions",
     "title": "时钟同步",
     "sub": "写入硬件时钟或从硬件时钟回读",
     "items": [
      {
       "label": "系统 → RTC",
       "op": "rtc_sync",
       "params": {
        "to": "hw"
       },
       "success": "已写入 RTC"
      },
      {
       "label": "RTC → 系统",
       "op": "rtc_sync",
       "params": {
        "to": "system"
       },
       "confirm": "会覆盖当前系统时间，继续？",
       "success": "已从 RTC 恢复",
       "danger": true
      }
     ],
     "hint": "「系统 → RTC」把当前系统时间写入硬件时钟；「RTC → 系统」反之。两者都需要 root 辅助服务。"
    },
    {
     "id": "limits-table",
     "type": "table",
     "title": "资源限制",
     "sub": "agent 进程的软/硬上限；修改其它进程用「修改限制」",
     "empty": "读不到限制项（进程权限不足或已退出）",
     "load": "limits",
     "data_path": "rows",
     "page_size": 10,
     "columns": [
      {
       "key": "item",
       "label": "项目",
       "min_width": 180
      },
      {
       "key": "soft",
       "label": "软限制",
       "width": 140
      },
      {
       "key": "hard",
       "label": "硬限制",
       "width": 140
      },
      {
       "key": "unit",
       "label": "单位",
       "width": 90
      }
     ]
    },
    {
     "id": "rlimit-set",
     "type": "form",
     "title": "修改限制",
     "display": "drawer",
     "trigger": "修改限制",
     "sub": "prlimit 到指定进程；提高硬限制需要 root 辅助服务",
     "fields": [
      {
       "key": "pid",
       "label": "PID",
       "ai_skip": true,
       "type": "number",
       "required": true,
       "min": 1,
       "hint": "要修改的进程；先在上面查到目标 PID"
      },
      {
       "key": "key",
       "label": "限制项",
       "ai_skip": true,
       "type": "select",
       "required": true,
       "auto_first": true,
       "options": [
        {
         "label": "打开文件数",
         "value": "nofile"
        },
        {
         "label": "进程数",
         "value": "nproc"
        },
        {
         "label": "核心转储大小",
         "value": "core"
        },
        {
         "label": "栈大小",
         "value": "stack"
        },
        {
         "label": "内存锁定",
         "value": "memlock"
        }
       ]
      },
      {
       "key": "soft",
       "label": "软限制",
       "hint": "数字或 unlimited；留空不改"
      },
      {
       "key": "hard",
       "label": "硬限制",
       "hint": "数字或 unlimited；留空不改"
      }
     ],
     "submit": "rlimit_set",
     "ai_form": "sysop.rlimit.rlimit_set",
     "submit_text": "修改",
     "confirm": "会改变该进程后续可分配的文件/进程/内存上限。",
     "danger": true
    },
    {
     "id": "core-stats",
     "type": "kv",
     "title": "core 配置",
     "sub": "core_pattern 与 systemd-coredump 的当前取值",
     "load": "coredump",
     "columns": 2,
     "items": [
      {
       "label": "生成规则（core_pattern）",
       "key": "pattern",
       "format": "mono"
      },
      {
       "label": "文件名带 PID",
       "key": "uses_pid",
       "format": "bool"
      },
      {
       "label": "suid 转储级别",
       "key": "suid_dumpable"
      },
      {
       "label": "systemd-coredump",
       "key": "systemd",
       "format": "bool"
      }
     ]
    },
    {
     "id": "core-form",
     "type": "form",
     "title": "修改 core 配置",
     "display": "drawer",
     "trigger": "修改 core 配置",
     "sub": "只改写入位置与命名，不清理已有转储文件",
     "load": "coredump",
     "default_from": {
      "pattern": "pattern",
      "uses_pid": "uses_pid"
     },
     "fields": [
      {
       "key": "pattern",
       "label": "core_pattern",
       "required": true,
       "placeholder": "core.%e.%p",
       "hint": "保留 %e（进程名）和 %p（pid）；以 | 开头表示交给管道程序"
      },
      {
       "key": "uses_pid",
       "label": "文件名带 PID",
       "type": "switch",
       "hint": "内核开启 core_uses_pid 时文件名额外带一次 pid"
      }
     ],
     "submit": "core_set",
     "submit_text": "应用",
     "ai_form": "sysop.core.core_pattern",
     "ai_map": {
      "usesPid": "uses_pid"
     },
     "confirm": "会改变后续崩溃转储的落盘位置，已有转储文件不受影响。"
    },
    {
     "id": "core-files",
     "type": "table",
     "title": "转储文件",
     "sub": "core_pattern 指向目录与 systemd-coredump 的文件；点行看完整信息",
     "empty": "还没有转储文件",
     "load": "coredump",
     "data_path": "files",
     "page_size": 10,
     "columns": [
      {
       "key": "name",
       "label": "文件",
       "min_width": 260,
       "format": "mono"
      },
      {
       "key": "size",
       "label": "大小",
       "width": 110,
       "format": "bytes"
      },
      {
       "key": "mtime_ms",
       "label": "时间",
       "width": 170,
       "format": "time_ms"
      }
     ],
     "row_detail": {
      "label": "详情",
      "title": "转储文件 $row.name",
      "fields": [
       {
        "label": "文件",
        "key": "name",
        "format": "mono"
       },
       {
        "label": "大小",
        "key": "size",
        "format": "bytes"
       },
       {
        "label": "时间",
        "key": "mtime_ms",
        "format": "time_ms"
       }
      ]
     }
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysop_host::id,
        rt_plugin_meta_sysop_host::name,
        rt_plugin_meta_sysop_host::version,
        rt_plugin_meta_sysop_host::description,
    kUi,
    kOps,
    rt_plugin_meta_sysop_host::arch,
    nullptr,
    rt_plugin_meta_sysop_host::default_enabled,
    __DATE__,
    rt_plugin_meta_sysop_host::kind,
    rt_plugin_meta_sysop_host::host_min,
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

// limits 不带 pid 时实现里取 getpid()；这个 op 要经 helper 执行，那里的
// getpid() 是辅助进程自己，卡片就会显示 helper 的限额（NOFILE 4096）。
// 插件跑在 agent 进程里，这里把默认 pid 填成当前进程，helper 才能读到 agent 的 /proc。
static json runPlugin(const std::string& op, const json& p) {
    json a = p;
    if (op == "limits" && !a.contains("pid")) a["pid"] = (long long)getpid();
    return rtsysop::runGroupHost(op, a);
}

RT_PLUGIN_INVOKE(runPlugin, "主机与系统返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"

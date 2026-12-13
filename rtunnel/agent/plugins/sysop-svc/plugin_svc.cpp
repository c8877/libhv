// 服务管理插件（sysop-svc）：包装 sysop_svc.cpp 的实现。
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
  "name": "svc_list",
  "title": "服务列表",
  "write": false,
  "timeout_ms": 25000
 },
 {
  "name": "svc_action",
  "title": "服务启停",
  "write": true
 },
 {
  "name": "svc_logs",
  "title": "服务日志",
  "write": false,
  "timeout_ms": 20000
 }
])JSON";

const char* kUi = R"JSON({
 "schema_version": 1,
 "order": 30,
 "category": "运维",
 "title": "服务管理",
 "nav": [
  {
   "id": "svc",
   "label": "服务",
   "cards": [
    {
     "id": "svc-list",
     "type": "table",
     "title": "服务",
     "sub": "行内启停；状态每 5 秒刷新",
     "load": "svc_list",
     "data_path": "rows",
     "page_size": 15,
     "refresh_ms": 5000,
     "action_width": 210,
     "columns": [
      {
       "key": "unit",
       "label": "服务",
       "width": 230,
       "format": "mono",
       "phone_width": 160
      },
      {
       "key": "active",
       "label": "状态",
       "width": 90,
       "format": "tag",
       "map": {
        "active": "运行中",
        "inactive": "已停止",
        "failed": "失败",
        "activating": "启动中",
        "deactivating": "停止中",
        "reloading": "重载中",
        "unknown": "未知"
       }
      },
      {
       "key": "enabled",
       "label": "开机",
       "width": 100,
       "format": "tag",
       "map": {
        "enabled": "已启用",
        "disabled": "已禁用",
        "masked": "已屏蔽",
        "static": "静态",
        "indirect": "间接",
        "-": "—"
       },
       "phone_hide": true
      },
      {
       "key": "description",
       "label": "说明",
       "min_width": 180,
       "phone_width": 140,
       "phone_hide": true
      }
     ],
     "actions": [
      {
       "label": "启动",
       "op": "svc_action",
       "params": {
        "unit": "$row.unit",
        "verb": "start"
       },
       "when": {
        "field": "active",
        "equals": "inactive"
       },
       "confirm": "$row.unit？"
      },
      {
       "label": "停止",
       "op": "svc_action",
       "params": {
        "unit": "$row.unit",
        "verb": "stop"
       },
       "when": {
        "field": "active",
        "equals": "active"
       },
       "confirm": "$row.unit？"
      },
      {
       "label": "重启",
       "op": "svc_action",
       "params": {
        "unit": "$row.unit",
        "verb": "restart"
       },
       "when": {
        "field": "active",
        "equals": "active"
       },
       "confirm": "$row.unit？"
      },
      {
       "label": "启用",
       "op": "svc_action",
       "params": {
        "unit": "$row.unit",
        "verb": "enable"
       },
       "when": {
        "field": "enabled",
        "equals": "disabled"
       },
       "confirm": "$row.unit 将随开机启动。"
      },
      {
       "label": "禁用",
       "op": "svc_action",
       "params": {
        "unit": "$row.unit",
        "verb": "disable"
       },
       "when": {
        "field": "enabled",
        "equals": "enabled"
       },
       "confirm": "$row.unit 将不再随开机启动。"
      },
      {
       "label": "取消屏蔽",
       "op": "svc_action",
       "params": {
        "unit": "$row.unit",
        "verb": "unmask"
       },
       "when": {
        "field": "enabled",
        "equals": "masked"
       },
       "confirm": "$row.unit 将恢复可启动。"
      },
      {
       "label": "屏蔽",
       "op": "svc_action",
       "params": {
        "unit": "$row.unit",
        "verb": "mask"
       },
       "when": {
        "field": "enabled",
        "equals": "enabled"
       },
       "danger": true,
       "confirm": "$row.unit 将被禁止启动，需要先取消屏蔽。"
      }
     ],
     "empty": "没有可管理的服务",
     "search": {
      "placeholder": "服务名 / 说明",
      "keys": [
       "unit",
       "description"
      ]
     },
     "facets": [
      {
       "key": "active",
       "label": "运行",
       "options": [
        {
         "label": "全部",
         "value": ""
        },
        {
         "label": "运行中",
         "value": "active"
        },
        {
         "label": "已停止",
         "value": "inactive"
        },
        {
         "label": "失败",
         "value": "failed"
        }
       ]
      },
      {
       "key": "enabled",
       "label": "开机",
       "options": [
        {
         "label": "全部",
         "value": ""
        },
        {
         "label": "已启用",
         "value": "enabled"
        },
        {
         "label": "已禁用",
         "value": "disabled"
        },
        {
         "label": "已屏蔽",
         "value": "masked"
        },
        {
         "label": "静态",
         "value": "static"
        }
       ]
      }
     ]
    },
    {
     "id": "svc-log",
     "type": "form",
     "title": "日志",
     "sub": "选中服务后跟随 journal（2 秒刷新）",
     "load": "svc_list",
     "fields": [
      {
       "key": "unit",
       "label": "服务",
       "type": "select",
       "required": true,
       "options_from": "rows",
       "option_label": "unit",
       "option_value": "unit",
       "auto_first": true
      },
      {
       "key": "lines",
       "label": "行数",
       "type": "number",
       "min": 20,
       "max": 500,
       "default": 100
      }
     ],
     "submit": "svc_logs",
     "submit_text": "查看",
     "show_result": true,
     "result_key": "text",
     "result_title": "日志",
     "result_refresh_ms": 2000,
     "result_meta": [
      {
       "label": "服务",
       "key": "unit"
      }
     ]
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-svc",
    "服务管理",
    "1.2.12",
    "systemd 服务列表、启停与 journal 日志",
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
    json out = rtsysop::runGroupSvc(name, p);
    if (!out.is_object()) out = json{{"ok", false}, {"error", "服务管理返回异常"}};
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

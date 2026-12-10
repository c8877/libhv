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
 "title": "服务管理",
 "nav": [
  {
   "id": "svc",
   "label": "服务",
   "cards": [
    {
     "id": "svc-log",
     "type": "form",
     "title": "查看日志",
     "sub": "读取 journal（最后 N 行），结果直接显示在下方",
     "fields": [
      {
       "key": "unit",
       "label": "服务名",
       "required": true,
       "placeholder": "sshd.service"
      },
      {
       "key": "lines",
       "label": "行数",
       "type": "number",
       "min": 20,
       "max": 500,
       "default": 200
      }
     ],
     "submit": "svc_logs",
     "submit_text": "查看",
     "show_result": true,
     "result_key": "text",
     "result_title": "日志",
     "result_meta": [
      {
       "label": "服务",
       "key": "unit"
      }
     ]
    },
    {
     "id": "svc-form",
     "type": "form",
     "title": "服务动作",
     "fields": [
      {
       "key": "unit",
       "label": "服务名",
       "required": true,
       "placeholder": "sshd.service"
      },
      {
       "key": "action",
       "label": "动作",
       "type": "select",
       "required": true,
       "options": [
        {
         "label": "启动",
         "value": "start"
        },
        {
         "label": "停止",
         "value": "stop"
        },
        {
         "label": "重启",
         "value": "restart"
        },
        {
         "label": "启用",
         "value": "enable"
        },
        {
         "label": "禁用",
         "value": "disable"
        },
        {
         "label": "屏蔽",
         "value": "mask"
        }
       ]
      }
     ],
     "submit": "svc_action",
     "submit_text": "执行",
     "confirm": "会立即影响该服务，继续？",
     "sub": "启停、使能、屏蔽；动作立即下发，不等 journal"
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-svc",
    "服务管理",
    "1.2.0",
    "systemd 服务启停与 journal 日志",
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

// 安全与账号插件（sysop-sec）：包装 sysop_sec.cpp 的实现。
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
  "name": "firewall",
  "title": "防火墙规则",
  "write": false,
  "timeout_ms": 12000
 },
 {
  "name": "fw",
  "title": "防火墙规则",
  "write": false,
  "timeout_ms": 12000
 },
 {
  "name": "fw_add",
  "title": "添加防火墙规则",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "fw_del",
  "title": "删除防火墙规则",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "users",
  "title": "账号与会话",
  "write": false
 },
 {
  "name": "user_lock",
  "title": "锁定/解锁账号",
  "write": true
 },
 {
  "name": "check_password",
  "title": "校验口令",
  "write": true
 }
])JSON";

const char* kUi = R"JSON({
 "schema_version": 1,
 "order": 40,
 "category": "运维",
 "title": "安全与账号",
 "nav": [
  {
   "id": "fw",
   "label": "防火墙",
   "cards": [
    {
     "id": "fw-kv",
     "type": "kv",
     "title": "防火墙",
     "sub": "当前后端、能否编辑、链与规则数量",
     "load": "firewall",
     "load_params": {},
     "columns": 2,
     "items": [
      {
       "label": "后端",
       "key": "backend"
      },
      {
       "label": "可编辑",
       "key": "editable",
       "format": "bool"
      },
      {
       "label": "链数量",
       "key": "chain_count"
      },
      {
       "label": "规则数量",
       "key": "rule_count"
      }
     ]
    },
    {
     "id": "fw-rules",
     "type": "table",
     "title": "规则",
     "load": "firewall",
     "load_params": {},
     "data_path": "rules",
     "page_size": 12,
     "sub": "删除会立即生效；链标识来自当前后端",
     "empty": "没有可管理的规则（策略链只有默认动作；ufw/firewalld 的规则见下方原始输出）",
     "columns": [
      {
       "key": "chain",
       "label": "链",
       "min_width": 180,
       "format": "mono"
      },
      {
       "key": "spec",
       "label": "规则",
       "min_width": 320,
       "format": "mono"
      }
     ],
     "actions": [
      {
       "label": "删除",
       "op": "fw_del",
       "danger": true,
       "confirm": "$row.id 这条规则将立即删除，可能断开管理连接。",
       "params": {
        "id": "$row.id"
       },
       "success": "已删除"
      }
     ],
     "action_width": 90
    },
    {
     "id": "fw-form",
     "type": "form",
     "title": "添加规则",
     "load": "firewall",
     "load_params": {},
     "sub": "先选链，再填该后端的规则写法",
     "fields": [
      {
       "key": "chain",
       "label": "链",
       "type": "select",
       "required": true,
       "options_from": "chains",
       "option_label": "id",
       "option_value": "id",
       "placeholder": "选择链"
      },
      {
       "key": "spec",
       "label": "规则",
       "required": true,
       "placeholder": "-p tcp --dport 22 -j ACCEPT",
       "hint": "nftables 写 tcp dport 22 accept；iptables 写 -p tcp --dport 22 -j ACCEPT"
      }
     ],
     "submit": "fw_add",
     "submit_text": "添加",
     "ai_form": "sysop.fw.fw_add",
     "confirm": "会立即修改防火墙，继续？"
    },
    {
     "id": "fw-text",
     "type": "text",
     "title": "原始规则（只读）",
     "sub": "后端自带的规则视图，便于和规则表对照",
     "load": "firewall",
     "data_path": "sections[0].text"
    }
   ]
  },
  {
   "id": "users",
   "label": "账号",
   "cards": [
    {
     "id": "users-note",
     "type": "text",
     "title": "锁定与密码",
     "load": "users",
     "key": "note",
     "hide_when_empty": true,
     "load_params": {},
     "plain": true,
     "sub": "账号锁定状态与「有密码」标记的来源"
    },
    {
     "id": "users-table",
     "type": "table",
     "title": "账号",
     "meta_scope": "users",
     "meta_key": "name",
     "load": "users",
     "data_path": "users",
     "page_size": 12,
     "sub": "锁定/解锁只对能读到 shadow 的账号显示",
     "empty": "没有可显示的账号",
     "search": {
      "keys": [
       "name"
      ],
      "placeholder": "用户名"
     },
     "facets": [
      {
       "key": "system",
       "label": "类型",
       "options": [
        {
         "label": "全部",
         "value": ""
        },
        {
         "label": "系统账号",
         "value": "true"
        },
        {
         "label": "普通账号",
         "value": "false"
        }
       ]
      },
      {
       "key": "locked",
       "label": "锁定",
       "options": [
        {
         "label": "全部",
         "value": ""
        },
        {
         "label": "已锁定",
         "value": "true"
        },
        {
         "label": "未锁定",
         "value": "false"
        }
       ]
      }
     ],
     "columns": [
      {
       "key": "name",
       "label": "用户名",
       "min_width": 140,
       "format": "mono"
      },
      {
       "key": "uid",
       "label": "UID",
       "width": 80,
       "align": "right"
      },
      {
       "key": "system",
       "label": "系统账号",
       "width": 100,
       "format": "bool"
      },
      {
       "key": "locked",
       "label": "锁定",
       "width": 80,
       "format": "bool"
      },
      {
       "key": "has_password",
       "label": "有密码",
       "width": 90,
       "format": "bool"
      },
      {
       "key": "home",
       "label": "主目录",
       "min_width": 160
      }
     ],
     "actions": [
      {
       "label": "锁定",
       "op": "user_lock",
       "params": {
        "name": "$row.name",
        "action": "lock"
       },
       "confirm": "$row.name 将无法再用密码登录。",
       "success": "已锁定",
       "when": {
        "field": "locked",
        "equals": false
       }
      },
      {
       "label": "解锁",
       "op": "user_lock",
       "params": {
        "name": "$row.name",
        "action": "unlock"
       },
       "confirm": "$row.name 将恢复密码登录。",
       "success": "已解锁",
       "when": {
        "field": "locked",
        "equals": true
       }
      }
     ]
    },
    {
     "id": "users-sessions",
     "type": "text",
     "title": "登录会话",
     "sub": "当前登录用户；没有会话时这张卡不显示",
     "load": "users",
     "key": "sessions_text",
     "hide_when_empty": true,
     "load_params": {}
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-sec",
    "安全与账号",
    "1.2.6",
    "防火墙规则、账号列表与锁定、口令校验",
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
    json out = rtsysop::runGroupSec(name, p);
    if (!out.is_object()) out = json{{"ok", false}, {"error", "安全与账号返回异常"}};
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

// 安全与账号插件（sysop-sec）：包装 sysop_sec.cpp 的实现。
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
 "schema_version": 3,
 "order": 40,
 "category": "运维",
 "title": "安全",
 "nav": [
  {
   "id": "fw",
   "label": "防火墙",
   "cards": [
    {
     "id": "fw-kv",
     "type": "kv",
     "title": "防火墙概览",
     "sub": "当前后端、能否编辑、链与规则数量；删除规则会立即生效",
     "load": "firewall",
     "load_params": {},
     "columns": 4,
     "items": [
      {
       "label": "后端",
       "key": "backend",
       "format": "mono"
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
     ],
     "region": "top"
    },
    {
     "id": "fw-rules",
     "type": "table",
     "title": "规则",
     "load": "firewall",
     "load_params": {},
     "data_path": "rules",
     "page_size": 10,
     "sub": "点规则行旁「删除」会立即生效；规则写法随后端不同",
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
     "action_width": 90,
     "region": "main"
    },
    {
     "id": "fw-form",
     "type": "form",
     "title": "添加规则",
     "load": "firewall",
     "load_params": {},
     "sub": "先选链，再填该后端的规则写法；可编辑后端才能添加",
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
     "confirm": "会立即修改防火墙，继续？",
     "display": "drawer",
     "region": "side",
     "trigger": "添加规则"
    },
    {
     "id": "fw-text",
     "type": "console",
     "title": "原始规则",
     "region": "main",
     "sub": "后端自带的规则视图（只读，可复制）",
     "load": "firewall",
     "load_params": {},
     "result_path": "sections[0].text",
     "result_title": "规则文本",
     "empty": "没有原始规则",
     "no_refresh": true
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
     "sub": "账号锁定状态与「有密码」标记的来源；读不到 shadow 时才显示这段说明",
     "region": "top"
    },
    {
     "id": "users-table",
     "type": "table",
     "title": "账号",
     "meta_scope": "users",
     "meta_key": "name",
     "load": "users",
     "data_path": "users",
     "page_size": 10,
     "sub": "锁定/解锁需要读取 shadow（root 辅助服务），只对可读账号显示",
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
     ],
     "region": "main"
    },
    {
     "id": "users-sessions",
     "type": "console",
     "title": "登录会话",
     "region": "side",
     "sub": "当前登录用户；没有会话时不显示",
     "load": "users",
     "key": "sessions_text",
     "result_path": "sessions_text",
     "result_title": "会话",
     "hide_when_empty": true
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysop_sec::id,
        rt_plugin_meta_sysop_sec::name,
        rt_plugin_meta_sysop_sec::version,
        rt_plugin_meta_sysop_sec::description,
    kUi,
    kOps,
    rt_plugin_meta_sysop_sec::arch,
    nullptr,
    rt_plugin_meta_sysop_sec::default_enabled,
    __DATE__,
    rt_plugin_meta_sysop_sec::kind,
    rt_plugin_meta_sysop_sec::host_min,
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

RT_PLUGIN_INVOKE(rtsysop::runGroupSec, "安全与账号返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"

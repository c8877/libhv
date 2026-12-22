// 网络管理插件（sysop-net）：包装 sysop_net.cpp 的实现。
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
  "name": "ip",
  "title": "地址与路由",
  "write": false
 },
 {
  "name": "ping",
  "title": "连通性测试",
  "write": false,
  "timeout_ms": 33000
 },
 {
  "name": "net_link",
  "title": "网口启停",
  "write": true
 },
 {
  "name": "net_rename",
  "title": "网口改名",
  "write": true
 },
 {
  "name": "net_addr_add",
  "title": "添加地址",
  "write": true
 },
 {
  "name": "net_addr_del",
  "title": "删除地址",
  "write": true
 },
 {
  "name": "net_config",
  "title": "网络配置",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "net_static",
  "title": "应用静态地址",
  "write": true,
  "timeout_ms": 55000
 },
 {
  "name": "net_dhcp",
  "title": "切换 DHCP",
  "write": true,
  "timeout_ms": 55000
 },
 {
  "name": "net_confirm",
  "title": "保留网络配置",
  "write": true
 },
 {
  "name": "net_rollback",
  "title": "回滚网络配置",
  "write": true,
  "timeout_ms": 30000
 },
 {
  "name": "route_add",
  "title": "添加路由",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "route_del",
  "title": "删除路由",
  "write": true,
  "timeout_ms": 12000
 }
])JSON";

const char* kUi = R"JSON({
 "schema_version": 3,
 "order": 50,
 "category": "运维",
 "title": "网络",
 "nav": [
  {
   "id": "addr",
   "label": "地址与路由",
   "cards": [
    {
     "id": "link-table",
     "type": "table",
     "title": "网卡",
     "region": "top",
     "sub": "点选接口后，下方地址/路由/邻居只显示该接口的数据；启用/停用会影响管理连接",
     "load": "ip",
     "load_params": {
      "scope": "link"
     },
     "data_path": "rows",
     "page_size": 10,
     "refresh_ms": 5000,
     "select": "single",
     "select_key": "ifname",
     "auto_select": false,
     "columns": [
      {
       "key": "ifname",
       "label": "接口",
       "width": 120,
       "format": "mono"
      },
      {
       "key": "state",
       "label": "状态",
       "width": 90,
       "format": "tag"
      },
      {
       "key": "mtu",
       "label": "MTU",
       "width": 80
      },
      {
       "key": "mac",
       "label": "MAC",
       "width": 170,
       "format": "mono"
      },
      {
       "key": "speed_mbps",
       "label": "速率 Mb/s",
       "width": 80,
       "align": "right",
       "phone_hide": true
      },
      {
       "key": "rx_bytes",
       "label": "收",
       "width": 100,
       "align": "right",
       "format": "bytes"
      },
      {
       "key": "tx_bytes",
       "label": "发",
       "width": 100,
       "align": "right",
       "format": "bytes",
       "phone_hide": true
      },
      {
       "key": "errors",
       "label": "错误",
       "width": 80,
       "align": "right",
       "phone_hide": true
      }
     ],
     "empty": "没有网卡",
     "row_detail": {
      "label": "详情",
      "title": "网卡 $row.ifname",
      "fields": [
       {
        "label": "接口",
        "key": "ifname",
        "format": "mono"
       },
       {
        "label": "状态",
        "key": "state"
       },
       {
        "label": "MTU",
        "key": "mtu"
       },
       {
        "label": "MAC",
        "key": "mac",
        "format": "mono"
       },
       {
        "label": "速率 Mb/s",
        "key": "speed_mbps"
       },
       {
        "label": "接收字节",
        "key": "rx_bytes",
        "format": "bytes"
       },
       {
        "label": "发送字节",
        "key": "tx_bytes",
        "format": "bytes"
       },
       {
        "label": "接收错误",
        "key": "rx_errors"
       },
       {
        "label": "发送错误",
        "key": "tx_errors"
       }
      ]
     },
     "actions": [
      {
       "label": "启用",
       "op": "net_link",
       "params": {
        "ifname": "$row.ifname",
        "action": "up"
       },
       "when": {
        "all": [
         {
          "field": "ifname",
          "not_equals": "lo"
         },
         {
          "field": "state",
          "in": [
           "DOWN",
           "LOWERLAYERDOWN",
           "NOTPRESENT"
          ]
         }
        ]
       },
       "confirm": "$row.ifname 将变为启用状态，可能立即开始收发流量。"
      },
      {
       "label": "停用",
       "op": "net_link",
       "params": {
        "ifname": "$row.ifname",
        "action": "down"
       },
       "when": {
        "all": [
         {
          "field": "ifname",
          "not_equals": "lo"
         },
         {
          "field": "state",
          "in": [
           "UP",
           "UNKNOWN"
          ]
         }
        ]
       },
       "danger": true,
       "confirm": "$row.ifname 将断开，管理连接可能立即中断。"
      }
     ]
    },
    {
     "id": "ip-table",
     "type": "table",
     "title": "地址",
     "sub": "已选接口：$sel.ifname（未选时显示全部）；5 秒刷新",
     "empty": "没有地址记录",
     "load": "ip",
     "load_params": {
      "scope": "addr"
     },
     "data_path": "rows",
     "page_size": 10,
     "sel_filter": "ifname",
     "columns": [
      {
       "key": "ifname",
       "label": "接口",
       "width": 120,
       "format": "mono"
      },
      {
       "key": "family",
       "label": "族",
       "width": 80
      },
      {
       "key": "address",
       "label": "地址",
       "min_width": 180,
       "format": "mono"
      },
      {
       "key": "prefixlen",
       "label": "前缀",
       "width": 80
      },
      {
       "key": "scope",
       "label": "范围",
       "width": 100
      }
     ],
     "refresh_ms": 5000,
     "meta_scope": "ip",
     "meta_key": "ifname",
     "actions": [
      {
       "label": "删除",
       "op": "net_addr_del",
       "params": {
        "ifname": "$row.ifname",
        "cidr": "$row.cidr"
       },
       "when": {
        "field": "ifname",
        "not_equals": "lo"
       },
       "danger": true,
       "confirm": "$row.ifname 上的 $row.cidr 将被删除，管理连接可能中断。"
      }
     ]
    },
    {
     "id": "route-table",
     "type": "table",
     "title": "路由",
     "sub": "已选接口：$sel.ifname（未选时显示全部）；按 metric 排序",
     "empty": "没有路由",
     "load": "ip",
     "load_params": {
      "scope": "route"
     },
     "data_path": "rows",
     "page_size": 10,
     "sel_filter": "ifname",
     "columns": [
      {
       "key": "dst",
       "label": "目标",
       "width": 180,
       "format": "mono",
       "phone_width": 150
      },
      {
       "key": "gateway",
       "label": "网关",
       "width": 150,
       "format": "mono",
       "phone_width": 130
      },
      {
       "key": "dev",
       "label": "设备",
       "width": 110,
       "format": "mono"
      },
      {
       "key": "protocol",
       "label": "协议",
       "width": 100,
       "phone_hide": true
      },
      {
       "key": "metric",
       "label": "metric",
       "width": 80,
       "phone_hide": true
      }
     ],
     "refresh_ms": 5000,
     "actions": [
      {
       "label": "删除",
       "op": "route_del",
       "params": {
        "dst": "$row.dst",
        "via": "$row.gateway",
        "dev": "$row.dev",
        "metric": "$row.metric"
       },
       "danger": true,
       "confirm": "$row.dst 的路由将被删除，管理连接可能中断。"
      }
     ]
    },
    {
     "id": "neigh-table",
     "type": "table",
     "title": "邻居",
     "sub": "ARP/NDP 缓存；已选接口：$sel.ifname（未选时显示全部）",
     "empty": "邻居缓存为空。",
     "load": "ip",
     "load_params": {
      "scope": "neigh"
     },
     "data_path": "rows",
     "page_size": 10,
     "sel_filter": "ifname",
     "columns": [
      {
       "key": "ip",
       "label": "地址",
       "width": 150,
       "format": "mono",
       "phone_width": 130
      },
      {
       "key": "dev",
       "label": "设备",
       "width": 110,
       "format": "mono"
      },
      {
       "key": "lladdr",
       "label": "链路地址",
       "width": 170,
       "format": "mono",
       "phone_width": 140
      },
      {
       "key": "state",
       "label": "状态",
       "width": 90,
       "format": "tag"
      }
     ],
     "refresh_ms": 5000
    },
    {
     "id": "addr-add",
     "type": "form",
     "title": "添加地址",
     "display": "drawer",
     "trigger": "添加地址",
     "sub": "临时生效（重启后丢失）；接口从现有网卡里选",
     "load": "ip",
     "load_params": {
      "scope": "link"
     },
     "default_from_sel": {
      "ifname": "ifname"
     },
     "fields": [
      {
       "key": "ifname",
       "label": "接口",
       "type": "select",
       "required": true,
       "options_from": "rows",
       "option_label": "ifname",
       "option_value": "ifname",
       "options_exclude": [
        "lo"
       ],
       "options_unique": true,
       "placeholder": "选择接口",
       "ai_skip": true
      },
      {
       "key": "cidr",
       "label": "地址/前缀",
       "required": true,
       "placeholder": "192.168.1.20/24",
       "hint": "IPv4/IPv6 都要带前缀长度",
       "ai_form": "sysop.addr.add_addr"
      }
     ],
     "submit": "net_addr_add",
     "submit_text": "添加",
     "ai_form": "sysop.addr.add_addr",
     "confirm": "立即在 $form.ifname 上添加 $form.cidr，管理连接可能中断。"
    },
    {
     "id": "route-add",
     "type": "form",
     "title": "添加路由",
     "display": "drawer",
     "trigger": "添加路由",
     "sub": "临时路由，重启后失效；目标写 default 或 CIDR",
     "load": "ip",
     "load_params": {
      "scope": "link"
     },
     "fields": [
      {
       "key": "dst",
       "label": "目标",
       "required": true,
       "placeholder": "default 或 10.0.0.0/8",
       "ai_form": "sysop.network.route_add"
      },
      {
       "key": "via",
       "label": "网关",
       "placeholder": "直连路由可留空",
       "ai_form": "sysop.network.route_add"
      },
      {
       "key": "dev",
       "label": "出口接口",
       "type": "select",
       "options_from": "rows",
       "option_label": "ifname",
       "option_value": "ifname",
       "options_exclude": [
        "lo"
       ],
       "options_unique": true,
       "placeholder": "选择接口",
       "ai_skip": true
      },
      {
       "key": "metric",
       "label": "metric",
       "type": "number",
       "min": 0,
       "placeholder": "可留空",
       "ai_form": "sysop.network.route_add"
      }
     ],
     "submit": "route_add",
     "submit_text": "添加",
     "ai_form": "sysop.network.route_add",
     "confirm": "立即添加路由 $form.dst，管理连接可能中断。"
    },
    {
     "id": "iface-rename",
     "type": "form",
     "title": "接口改名",
     "display": "drawer",
     "trigger": "接口改名",
     "sub": "依赖旧名字的防火墙、DHCP 与脚本需要同步改",
     "load": "ip",
     "load_params": {
      "scope": "link"
     },
     "default_from_sel": {
      "ifname": "ifname"
     },
     "fields": [
      {
       "key": "ifname",
       "label": "原接口",
       "type": "select",
       "required": true,
       "options_from": "rows",
       "option_label": "ifname",
       "option_value": "ifname",
       "options_exclude": [
        "lo"
       ],
       "options_unique": true,
       "placeholder": "选择接口",
       "ai_skip": true
      },
      {
       "key": "name",
       "label": "新名称",
       "required": true,
       "placeholder": "lan0",
       "hint": "最长 15 个字符，只能字母、数字、. _ -",
       "ai_form": "sysop.network.iface_rename"
      }
     ],
     "submit": "net_rename",
     "submit_text": "改名",
     "ai_form": "sysop.network.iface_rename",
     "confirm": "把 $form.ifname 改名为 $form.name，管理连接可能中断。"
    }
   ]
  },
  {
   "id": "ping",
   "label": "连通性",
   "cards": [
    {
     "id": "ping-console",
     "type": "console",
     "title": "Ping",
     "sub": "最多 10 个包，结果保留最近一次",
     "fields": [
      {
       "key": "host",
       "label": "目标",
       "required": true,
       "placeholder": "192.168.1.1"
      },
      {
       "key": "count",
       "label": "次数",
       "type": "number",
       "min": 1,
       "max": 10,
       "default": 4
      }
     ],
     "submit": "ping",
     "submit_text": "开始",
     "result_path": "text",
     "result_title": "输出",
     "presets": [
      {
       "label": "网关 192.168.1.1",
       "set": {
        "host": "192.168.1.1",
        "count": 4
       }
      }
     ],
     "result_meta": [
      {
       "label": "目标",
       "key": "host"
      },
      {
       "label": "可达",
       "key": "reachable",
       "format": "bool"
      },
      {
       "label": "丢包",
       "key": "summary"
      }
     ],
     "empty": "还没有执行 Ping"
    }
   ]
  },
  {
   "id": "cfg",
   "label": "配置与回滚",
   "cards": [
    {
     "id": "net-form",
     "type": "form",
     "title": "静态地址",
     "display": "drawer",
     "trigger": "应用静态地址",
     "sub": "应用后需要确认，否则超时自动回滚；提交成功后底部出现倒计时条",
     "load": "ip",
     "load_params": {
      "scope": "link"
     },
     "default_from_sel": {
      "ifname": "ifname"
     },
     "fields": [
      {
       "key": "ifname",
       "label": "接口",
       "type": "select",
       "required": true,
       "options_from": "rows",
       "option_label": "ifname",
       "option_value": "ifname",
       "options_exclude": [
        "lo"
       ],
       "placeholder": "选择接口",
       "ai_skip": true
      },
      {
       "key": "cidr",
       "label": "地址/前缀",
       "required": true,
       "placeholder": "192.168.1.50/24"
      },
      {
       "key": "gateway",
       "label": "网关",
       "placeholder": "192.168.1.1"
      },
      {
       "key": "dns",
       "label": "DNS",
       "placeholder": "223.5.5.5 8.8.8.8",
       "hint": "多个用空格分隔，留空表示不改"
      },
      {
       "key": "rollback_sec",
       "label": "回滚窗口",
       "type": "number",
       "min": 0,
       "max": 900,
       "placeholder": "120",
       "hint": "秒，0–900；留空按 120 秒",
       "ai_focus": "rollback"
      }
     ],
     "submit": "net_static",
     "submit_text": "应用",
     "ai_form": "sysop.network.net_static",
     "confirm": "会短暂断开网络，随后需要确认，继续？",
     "rollback": {
      "seconds_key": "rollback_sec",
      "target_key": "ifname",
      "keep_op": "net_confirm",
      "rollback_op": "net_rollback",
      "keep_text": "保留配置",
      "rollback_text": "立即回滚",
      "keep_success": "已保留配置",
      "rollback_success": "已回滚配置",
      "rollback_confirm": "立即回滚到上一个可用配置？管理连接可能短暂中断。"
     }
    },
    {
     "id": "dhcp-form",
     "type": "form",
     "title": "切换到 DHCP",
     "display": "drawer",
     "trigger": "切换到 DHCP",
     "sub": "由 DHCP 重新分配地址，同样需要确认保留",
     "load": "ip",
     "load_params": {
      "scope": "link"
     },
     "default_from_sel": {
      "ifname": "ifname"
     },
     "fields": [
      {
       "key": "ifname",
       "label": "接口",
       "type": "select",
       "required": true,
       "options_from": "rows",
       "option_label": "ifname",
       "option_value": "ifname",
       "options_exclude": [
        "lo"
       ],
       "placeholder": "选择接口",
       "ai_skip": true
      },
      {
       "key": "rollback_sec",
       "label": "回滚窗口",
       "type": "number",
       "min": 0,
       "max": 900,
       "placeholder": "120",
       "hint": "秒，0–900；留空按 120 秒",
       "ai_focus": "rollback"
      }
     ],
     "submit": "net_dhcp",
     "submit_text": "切换",
     "ai_form": "sysop.network.net_dhcp",
     "confirm": "会释放当前地址并重新获取，可能断开管理连接，继续？",
     "rollback": {
      "seconds_key": "rollback_sec",
      "target_key": "ifname",
      "keep_op": "net_confirm",
      "rollback_op": "net_rollback",
      "keep_text": "保留配置",
      "rollback_text": "立即回滚",
      "keep_success": "已保留配置",
      "rollback_success": "已回滚配置",
      "rollback_confirm": "立即回滚到上一个可用配置？管理连接可能短暂中断。"
     }
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysop_net::id,
        rt_plugin_meta_sysop_net::name,
        rt_plugin_meta_sysop_net::version,
        rt_plugin_meta_sysop_net::description,
    kUi,
    kOps,
    rt_plugin_meta_sysop_net::arch,
    nullptr,
    rt_plugin_meta_sysop_net::default_enabled,
    __DATE__,
    rt_plugin_meta_sysop_net::kind,
    rt_plugin_meta_sysop_net::host_min,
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

RT_PLUGIN_INVOKE(rtsysop::runGroupNet, "网络管理返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

} // extern "C"

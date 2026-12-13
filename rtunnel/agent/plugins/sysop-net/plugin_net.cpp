// 网络管理插件（sysop-net）：包装 sysop_net.cpp 的实现。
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
 "schema_version": 1,
 "title": "网络管理",
 "nav": [
  {
   "id": "addr",
   "label": "地址与路由",
   "cards": [
    {
     "id": "ip-table",
     "type": "table",
     "title": "地址",
     "sub": "逐接口的 IPv4/IPv6 地址，5 秒刷新",
     "empty": "没有地址记录",
     "load": "ip",
     "load_params": {
      "scope": "addr"
     },
     "data_path": "rows",
     "page_size": 12,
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
     "refresh_ms": 5000
    },
    {
     "id": "link-table",
     "type": "table",
     "title": "网卡",
     "sub": "链路状态、MTU 与 MAC，5 秒刷新",
     "load": "ip",
     "load_params": {
      "scope": "link"
     },
     "data_path": "rows",
     "page_size": 12,
     "refresh_ms": 5000,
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
       "width": 180,
       "format": "mono"
      }
     ],
     "empty": "没有网卡"
    },
    {
     "id": "route-table",
     "type": "table",
     "title": "路由",
     "sub": "按 metric 排序；default 为默认路由",
     "load": "ip",
     "load_params": {
      "scope": "route"
     },
     "data_path": "rows",
     "page_size": 12,
     "refresh_ms": 5000,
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
     "empty": "没有路由"
    },
    {
     "id": "neigh-table",
     "type": "table",
     "title": "邻居",
     "sub": "ARP/NDP 缓存",
     "load": "ip",
     "load_params": {
      "scope": "neigh"
     },
     "data_path": "rows",
     "page_size": 12,
     "refresh_ms": 5000,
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
     "empty": "邻居缓存为空。"
    }
   ]
  },
  {
   "id": "ping",
   "label": "连通性",
   "cards": [
    {
     "id": "ping-form",
     "type": "form",
     "title": "Ping",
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
       "max": 10
      }
     ],
     "submit": "ping",
     "submit_text": "开始",
     "sub": "最多 10 个包，结果直接显示在下方",
     "show_result": true,
     "result_key": "text",
     "result_title": "输出",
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
     ]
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
     "sub": "应用后需要确认，否则超时回滚",
     "load": "ip",
     "load_params": {
      "scope": "link"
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
       "placeholder": "选择接口"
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
      }
     ],
     "submit": "net_static",
     "submit_text": "应用",
     "confirm": "会短暂断开网络，随后需要确认，继续？"
    },
    {
     "id": "dhcp-form",
     "type": "form",
     "title": "切换到 DHCP",
     "sub": "由 DHCP 重新分配地址，同样需要确认保留",
     "load": "ip",
     "load_params": {
      "scope": "link"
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
       "placeholder": "选择接口"
      },
      {
       "key": "rollback_sec",
       "label": "回滚窗口",
       "type": "number",
       "min": 0,
       "max": 900,
       "placeholder": "120",
       "hint": "秒，0–900；留空按 120 秒"
      }
     ],
     "submit": "net_dhcp",
     "submit_text": "切换",
     "confirm": "会释放当前地址并重新获取，可能断开管理连接，继续？"
    },
    {
     "id": "net-act",
     "type": "actions",
     "title": "保留/回滚",
     "sub": "应用后在窗口内点「保留配置」，否则自动回滚",
     "items": [
      {
       "label": "保留配置",
       "op": "net_confirm",
       "success": "已保留"
      },
      {
       "label": "回滚",
       "op": "net_rollback",
       "danger": true,
       "confirm": "立即回滚到上一个可用配置？"
      }
     ],
     "hint": "应用静态地址后需要在超时前「保留配置」，否则会自动回滚；也可以立即手动回滚。"
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-net",
    "网络管理",
    "1.2.7",
    "地址/路由/网卡/邻居、连通性测试、静态/DHCP 切换与回滚",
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
    json out = rtsysop::runGroupNet(name, p);
    if (!out.is_object()) out = json{{"ok", false}, {"error", "网络管理返回异常"}};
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

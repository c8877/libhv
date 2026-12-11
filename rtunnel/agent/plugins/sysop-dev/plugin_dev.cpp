// 外设插件（sysop-dev）：包装 sysop_dev.cpp 的实现。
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
  "name": "usb",
  "title": "USB 设备",
  "write": false
 },
 {
  "name": "gpio",
  "title": "GPIO 列表",
  "write": false
 },
 {
  "name": "gpio_read",
  "title": "读取 GPIO",
  "write": true
 },
 {
  "name": "gpio_apply",
  "title": "设置 GPIO",
  "write": true
 },
 {
  "name": "gpio_release",
  "title": "释放 GPIO",
  "write": true
 },
 {
  "name": "wpa",
  "title": "Wi-Fi 状态",
  "write": false
 },
 {
  "name": "wifi",
  "title": "Wi-Fi 扫描",
  "write": false,
  "timeout_ms": 12000
 },
 {
  "name": "wifi_set",
  "title": "连接 Wi-Fi",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "modem",
  "title": "4G 状态",
  "write": false
 },
 {
  "name": "modem_set",
  "title": "配置 4G",
  "write": true,
  "timeout_ms": 12000
 },
 {
  "name": "ble",
  "title": "蓝牙状态",
  "write": false
 },
 {
  "name": "ble_set",
  "title": "蓝牙操作",
  "write": true
 },
 {
  "name": "i2c",
  "title": "I2C 扫描",
  "write": false
 },
 {
  "name": "spi",
  "title": "SPI 设备",
  "write": false
 }
])JSON";

const char* kUi = R"JSON({
 "title": "外设",
 "nav": [
  {
   "id": "usb",
   "label": "USB",
   "cards": [
    {
     "id": "usb-table",
     "type": "table",
     "title": "USB 设备",
     "load": "usb",
     "data_path": "rows",
     "page_size": 12,
     "refresh_ms": 10000,
     "columns": [
      {
       "key": "bus",
       "label": "总线",
       "width": 80
      },
      {
       "key": "dev",
       "label": "设备",
       "width": 80,
       "format": "mono"
      },
      {
       "key": "vendor_id",
       "label": "VID",
       "width": 90
      },
      {
       "key": "product_id",
       "label": "PID",
       "width": 90
      },
      {
       "key": "product",
       "label": "名称",
       "min_width": 200
      }
     ],
     "empty": "没有 USB 设备"
    }
   ]
  },
  {
   "id": "gpio",
   "label": "GPIO",
   "cards": [
    {
     "id": "gpio-lines",
     "type": "table",
     "title": "GPIO 引脚",
     "sub": "选芯片后列出引脚；申请/释放需要 root",
     "load": "gpio",
     "data_path": "lines",
     "filter": {
      "key": "chip",
      "options_from": "chips",
      "option_label": "name",
      "option_value": "name",
      "auto_first": true,
      "placeholder": "选择芯片"
     },
     "page_size": 20,
     "action_width": 230,
     "columns": [
      {
       "key": "num",
       "label": "编号",
       "width": 80,
       "format": "mono"
      },
      {
       "key": "name",
       "label": "名称",
       "min_width": 120
      },
      {
       "key": "consumer",
       "label": "占用者",
       "min_width": 120
      },
      {
       "key": "direction",
       "label": "方向",
       "width": 70,
       "format": "tag"
      },
      {
       "key": "value",
       "label": "电平",
       "width": 70
      },
      {
       "key": "busy",
       "label": "占用",
       "width": 70,
       "format": "tag"
      }
     ],
     "actions": [
      {
       "label": "设高",
       "op": "gpio_apply",
       "params": {
        "num": "$row.num",
        "direction": "out",
        "value": 1
       },
       "confirm": "把该引脚设为输出高电平？"
      },
      {
       "label": "设低",
       "op": "gpio_apply",
       "params": {
        "num": "$row.num",
        "direction": "out",
        "value": 0
       },
       "confirm": "把该引脚设为输出低电平？"
      },
      {
       "label": "释放",
       "op": "gpio_release",
       "params": {
        "num": "$row.num"
       },
       "danger": true,
       "when": {
        "field": "ours",
        "equals": true
       },
       "confirm": "释放该引脚？"
      }
     ],
     "empty": "没有可用的 GPIO 线"
    },
    {
     "id": "gpio-apply",
     "type": "form",
     "title": "设置引脚",
     "sub": "方向/上下拉与驱动能力在这里指定",
     "fields": [
      {
       "key": "num",
       "label": "引脚编号",
       "type": "number",
       "required": true,
       "min": 0,
       "max": 1048575
      },
      {
       "key": "direction",
       "label": "方向",
       "type": "select",
       "required": true,
       "default": "out",
       "options": [
        {
         "label": "输出 out",
         "value": "out"
        },
        {
         "label": "输入 in",
         "value": "in"
        }
       ]
      },
      {
       "key": "value",
       "label": "电平",
       "type": "select",
       "required": true,
       "default": 0,
       "options": [
        {
         "label": "低 0",
         "value": 0
        },
        {
         "label": "高 1",
         "value": 1
        }
       ]
      },
      {
       "key": "active_low",
       "label": "低有效",
       "type": "switch"
      },
      {
       "key": "drive",
       "label": "驱动",
       "type": "select",
       "required": true,
       "default": "push-pull",
       "options": [
        {
         "label": "推挽 push-pull",
         "value": "push-pull"
        },
        {
         "label": "开漏 open-drain",
         "value": "open-drain"
        },
        {
         "label": "开源 open-source",
         "value": "open-source"
        }
       ]
      }
     ],
     "submit": "gpio_apply",
     "submit_text": "申请并设置",
     "show_result": true,
     "result_title": "引脚状态"
    },
    {
     "id": "gpio-read",
     "type": "form",
     "title": "读取引脚",
     "sub": "没有申请过的引脚按输入读一次",
     "fields": [
      {
       "key": "num",
       "label": "引脚编号",
       "type": "number",
       "required": true,
       "min": 0,
       "max": 1048575
      }
     ],
     "submit": "gpio_read",
     "submit_text": "读取",
     "show_result": true,
     "result_title": "引脚状态"
    }
   ]
  },
  {
   "id": "wifi",
   "label": "Wi-Fi",
   "cards": [
    {
     "id": "wifi-ifaces",
     "type": "table",
     "title": "无线接口",
     "load": "wifi",
     "data_path": "interfaces",
     "page_size": 8,
     "refresh_ms": 5000,
     "action_width": 90,
     "columns": [
      {
       "key": "name",
       "label": "接口",
       "width": 110
      },
      {
       "key": "state",
       "label": "链路",
       "width": 90,
       "format": "tag"
      },
      {
       "key": "ip",
       "label": "IP",
       "width": 130
      },
      {
       "key": "ssid",
       "label": "SSID",
       "min_width": 150
      },
      {
       "key": "signal",
       "label": "信号",
       "width": 80
      },
      {
       "key": "wpa_state",
       "label": "WPA",
       "width": 100,
       "format": "tag"
      }
     ],
     "actions": [
      {
       "label": "断开",
       "op": "wifi_set",
       "params": {
        "action": "disconnect",
        "iface": "$row.name"
       },
       "danger": true,
       "when": {
        "field": "wpa_state",
        "equals": "COMPLETED"
       },
       "confirm": "断开当前 Wi-Fi？"
      }
     ],
     "empty": "没有无线接口"
    },
    {
     "id": "wifi-scan",
     "type": "table",
     "title": "扫描结果",
     "sub": "首次扫描需要几秒",
     "load": "wifi",
     "load_params": {
      "action": "scan"
     },
     "data_path": "scan",
     "page_size": 12,
     "columns": [
      {
       "key": "ssid",
       "label": "SSID",
       "min_width": 170
      },
      {
       "key": "bssid",
       "label": "BSSID",
       "width": 150,
       "format": "mono"
      },
      {
       "key": "signal",
       "label": "信号",
       "width": 80
      },
      {
       "key": "freq",
       "label": "频段 MHz",
       "width": 110
      },
      {
       "key": "flags",
       "label": "加密",
       "min_width": 160
      }
     ],
     "empty": "未扫描到网络（需要 wpa_supplicant / iw）"
    },
    {
     "id": "wifi-connect",
     "type": "form",
     "title": "连接 Wi-Fi",
     "load": "wifi",
     "fields": [
      {
       "key": "iface",
       "label": "接口",
       "type": "select",
       "required": true,
       "options_from": "interfaces",
       "option_label": "name",
       "option_value": "name",
       "auto_first": true
      },
      {
       "key": "ssid",
       "label": "SSID",
       "type": "text",
       "required": true,
       "placeholder": "无线名称"
      },
      {
       "key": "psk",
       "label": "密码",
       "type": "password",
       "hint": "开放网络留空；WPA 密码 8–63 位"
      }
     ],
     "params": {
      "action": "connect"
     },
     "submit": "wifi_set",
     "submit_text": "连接",
     "show_result": true,
     "result_title": "结果"
    }
   ]
  },
  {
   "id": "modem",
   "label": "4G",
   "cards": [
    {
     "id": "modem-list",
     "type": "table",
     "title": "模块",
     "load": "modem",
     "data_path": "modems",
     "page_size": 6,
     "refresh_ms": 5000,
     "action_width": 90,
     "columns": [
      {
       "key": "index",
       "label": "编号",
       "width": 70
      },
      {
       "key": "model",
       "label": "型号",
       "width": 150
      },
      {
       "key": "state",
       "label": "状态",
       "width": 110,
       "format": "tag"
      },
      {
       "key": "operator",
       "label": "运营商",
       "width": 120
      },
      {
       "key": "signal",
       "label": "信号",
       "width": 80
      },
      {
       "key": "registration",
       "label": "注册",
       "width": 110
      },
      {
       "key": "imei",
       "label": "IMEI",
       "width": 160
      },
      {
       "key": "own_number",
       "label": "本机号",
       "width": 130
      }
     ],
     "actions": [
      {
       "label": "断开",
       "op": "modem_set",
       "params": {
        "action": "disconnect",
        "modem": "$row.index"
       },
       "danger": true,
       "when": {
        "field": "state",
        "equals": "connected"
       },
       "confirm": "断开蜂窝连接？"
      }
     ],
     "empty": "没有检测到 4G 模块（需要 ModemManager）"
    },
    {
     "id": "modem-ifaces",
     "type": "table",
     "title": "蜂窝网口",
     "load": "modem",
     "data_path": "interfaces",
     "page_size": 8,
     "refresh_ms": 5000,
     "columns": [
      {
       "key": "name",
       "label": "接口",
       "width": 110
      },
      {
       "key": "state",
       "label": "链路",
       "width": 90,
       "format": "tag"
      },
      {
       "key": "ip",
       "label": "IP",
       "width": 140
      }
     ],
     "empty": "没有蜂窝网口"
    },
    {
     "id": "modem-connect",
     "type": "form",
     "title": "APN 与拨号",
     "sub": "连接会先保存 APN，再拨号",
     "load": "modem",
     "fields": [
      {
       "key": "modem",
       "label": "模块",
       "type": "select",
       "options_from": "modems",
       "option_label": "model",
       "option_value": "index",
       "auto_first": true
      },
      {
       "key": "apn",
       "label": "APN",
       "type": "text",
       "required": true,
       "placeholder": "cmnet / 3gnet / internet"
      },
      {
       "key": "username",
       "label": "用户名",
       "type": "text"
      },
      {
       "key": "password",
       "label": "密码",
       "type": "password"
      }
     ],
     "params": {
      "action": "connect"
     },
     "submit": "modem_set",
     "submit_text": "保存并拨号",
     "show_result": true,
     "result_title": "结果"
    }
   ]
  },
  {
   "id": "ble",
   "label": "蓝牙",
   "cards": [
    {
     "id": "ble-adapters",
     "type": "table",
     "title": "适配器",
     "load": "ble",
     "data_path": "adapters",
     "page_size": 6,
     "refresh_ms": 5000,
     "action_width": 100,
     "columns": [
      {
       "key": "hci",
       "label": "适配器",
       "width": 100,
       "format": "mono"
      },
      {
       "key": "name",
       "label": "名称",
       "min_width": 140
      },
      {
       "key": "address",
       "label": "地址",
       "width": 150,
       "format": "mono"
      },
      {
       "key": "powered",
       "label": "电源",
       "width": 80,
       "format": "tag"
      },
      {
       "key": "discoverable",
       "label": "可发现",
       "width": 90,
       "format": "tag"
      }
     ],
     "actions": [
      {
       "label": "上电",
       "op": "ble_set",
       "params": {
        "action": "on",
        "hci": "$row.hci"
       },
       "when": {
        "field": "powered",
        "equals": false
       },
       "confirm": "打开蓝牙适配器？"
      },
      {
       "label": "断电",
       "op": "ble_set",
       "params": {
        "action": "off",
        "hci": "$row.hci"
       },
       "when": {
        "field": "powered",
        "equals": true
       },
       "confirm": "关闭蓝牙适配器？"
      }
     ],
     "empty": "没有蓝牙适配器"
    },
    {
     "id": "ble-devices",
     "type": "table",
     "title": "周边设备",
     "sub": "扫描需要数秒",
     "load": "ble",
     "load_params": {
      "action": "scan"
     },
     "data_path": "devices",
     "page_size": 12,
     "columns": [
      {
       "key": "name",
       "label": "名称",
       "min_width": 160
      },
      {
       "key": "address",
       "label": "地址",
       "width": 150,
       "format": "mono"
      },
      {
       "key": "rssi",
       "label": "RSSI",
       "width": 80
      }
     ],
     "empty": "未扫描到设备（需要 bluetoothctl）"
    }
   ]
  },
  {
   "id": "i2c",
   "label": "I2C",
   "cards": [
    {
     "id": "i2c-buses",
     "type": "table",
     "title": "总线",
     "load": "i2c",
     "data_path": "buses",
     "page_size": 8,
     "columns": [
      {
       "key": "bus",
       "label": "总线",
       "width": 80
      },
      {
       "key": "dev",
       "label": "设备",
       "width": 150,
       "format": "mono"
      },
      {
       "key": "name",
       "label": "控制器",
       "min_width": 200
      }
     ],
     "empty": "没有 I2C 总线"
    },
    {
     "id": "i2c-scan",
     "type": "table",
     "title": "地址扫描",
     "sub": "选总线后扫描从机地址",
     "load": "i2c",
     "data_path": "addresses",
     "filter": {
      "key": "bus",
      "options_from": "buses",
      "option_label": "name",
      "option_value": "bus",
      "placeholder": "选择总线"
     },
     "page_size": 12,
     "columns": [
      {
       "key": "hex",
       "label": "地址",
       "width": 90,
       "format": "mono"
      },
      {
       "key": "addr",
       "label": "十进制",
       "width": 90
      },
      {
       "key": "busy",
       "label": "被驱动占用",
       "width": 120,
       "format": "tag"
      }
     ],
     "empty": "总线上没有从机（需要 i2cdetect）"
    }
   ]
  },
  {
   "id": "spi",
   "label": "SPI",
   "cards": [
    {
     "id": "spi-devices",
     "type": "table",
     "title": "设备节点",
     "load": "spi",
     "data_path": "devices",
     "page_size": 12,
     "columns": [
      {
       "key": "node",
       "label": "节点",
       "width": 140,
       "format": "mono"
      },
      {
       "key": "bus",
       "label": "总线",
       "width": 80
      },
      {
       "key": "cs",
       "label": "片选",
       "width": 80
      },
      {
       "key": "modalias",
       "label": "驱动",
       "min_width": 160
      }
     ],
     "empty": "没有 spidev 节点"
    },
    {
     "id": "spi-masters",
     "type": "table",
     "title": "控制器",
     "load": "spi",
     "data_path": "masters",
     "page_size": 8,
     "columns": [
      {
       "key": "name",
       "label": "控制器",
       "width": 160
      },
      {
       "key": "modalias",
       "label": "驱动",
       "min_width": 180
      }
     ],
     "empty": "没有 SPI 控制器"
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-dev",
    "外设",
    "1.3.0",
    "USB、GPIO、Wi-Fi、4G、蓝牙、I2C、SPI",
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
    json out = rtsysop::runGroupDev(name, p);
    if (!out.is_object()) out = json{{"ok", false}, {"error", "外设返回异常"}};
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

// 外设插件（sysop-dev）：包装 sysop_dev.cpp 的实现。
//
// 一个插件只负责一组 op，安装/卸载/重载互不影响；ABI 与调用约定见
// agent/plugin/rt_plugin.h，界面由 ui_json 描述。
#include "rt_plugin.h"
#include "plugin_meta_generated.h"
#include "rt_plugin_json.hpp"
#include "sysop_groups.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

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
 },
 {
  "name": "serial",
  "title": "串口列表与配置",
  "write": false
 },
 {
  "name": "serial_config_save",
  "title": "保存串口配置",
  "write": true
 },
 {
  "name": "serial_config_delete",
  "title": "删除串口配置",
  "write": true
 },
 {
  "name": "serial_open",
  "title": "串口控制台",
  "write": true,
  "stream": true
 }
])JSON";

const char* kUi = R"JSON({
 "schema_version": 3,
 "order": 60,
 "category": "运维",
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
     "sub": "热插拔后点刷新；点行看完整属性；10 秒自动更新",
     "meta_scope": "usb",
     "meta_key": "node",
     "load": "usb",
     "data_path": "rows",
     "page_size": 10,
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
     "empty": "没有 USB 设备",
     "row_detail": {
      "label": "详情",
      "title": "USB 设备 $row.product",
      "fields": [
       {
        "label": "总线",
        "key": "bus"
       },
       {
        "label": "设备号",
        "key": "dev"
       },
       {
        "label": "VID",
        "key": "vendor_id",
        "format": "mono"
       },
       {
        "label": "PID",
        "key": "product_id",
        "format": "mono"
       },
       {
        "label": "名称",
        "key": "product"
       },
       {
        "label": "厂商",
        "key": "manufacturer"
       },
       {
        "label": "速率",
        "key": "speed"
       }
      ]
     }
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
     "meta_scope": "gpio",
     "meta_key": "name",
     "sub": "选芯片后列出引脚；点行选中后可用「自定义引脚」预填编号；申请/释放需要 root",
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
     "page_size": 10,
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
       "min_width": 120,
       "phone_hide": true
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
       "format": "tag",
       "phone_hide": true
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
       "when": {
        "field": "busy",
        "equals": false
       },
       "confirm": "把 $row.name 设为输出高电平？"
      },
      {
       "label": "设低",
       "op": "gpio_apply",
       "params": {
        "num": "$row.num",
        "direction": "out",
        "value": 0
       },
       "when": {
        "field": "busy",
        "equals": false
       },
       "confirm": "把 $row.name 设为输出低电平？"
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
       "confirm": "释放 $row.name？驱动可能需要重新申请该引脚"
      }
     ],
     "empty": "没有可用的 GPIO 线",
     "select": "single",
     "select_key": "num"
    },
    {
     "id": "gpio-apply",
     "type": "form",
     "title": "设置引脚",
     "sub": "方向/上下拉与驱动能力在这里指定；选中引脚后自动预填编号",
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
     "result_title": "引脚状态",
     "display": "drawer",
     "trigger": "自定义引脚",
     "default_from_sel": {
      "num": "num"
     }
    },
    {
     "id": "gpio-read",
     "type": "form",
     "title": "读取引脚",
     "sub": "没有申请过的引脚按输入读一次；选中引脚后自动预填编号",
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
     "result_title": "引脚状态",
     "display": "drawer",
     "trigger": "读取引脚",
     "default_from_sel": {
      "num": "num"
     }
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
     "sub": "每 5 秒刷新；断开会让管理连接中断；选中接口后连接表单会带入",
     "load": "wifi",
     "data_path": "interfaces",
     "page_size": 10,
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
       "confirm": "$row.name 上的 Wi-Fi 将断开，管理连接可能中断"
      }
     ],
     "empty": "没有无线接口",
     "select": "single",
     "select_key": "name"
    },
    {
     "id": "wifi-scan",
     "type": "table",
     "title": "扫描结果",
     "sub": "首次扫描需要几秒；点选热点后「连接 Wi-Fi」会预填 SSID",
     "load": "wifi",
     "load_params": {
      "action": "scan"
     },
     "data_path": "scan",
     "page_size": 10,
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
     "empty": "未扫描到网络（需要 wpa_supplicant / iw）",
     "select": "single",
     "select_key": "bssid"
    },
    {
     "id": "wifi-connect",
     "type": "form",
     "title": "连接 Wi-Fi",
     "sub": "凭据保存在本机 wpa_supplicant，不落管理端；选中热点后预填 SSID",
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
     "result_title": "结果",
     "display": "drawer",
     "trigger": "连接 Wi-Fi",
     "default_from_sel": {
      "ssid": "ssid"
     }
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
     "sub": "ModemManager 报告的模块状态，5 秒刷新",
     "load": "modem",
     "data_path": "modems",
     "page_size": 10,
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
       "confirm": "$row.model 的蜂窝连接将断开，管理连接可能中断"
      }
     ],
     "empty": "没有检测到 4G 模块（需要 ModemManager）",
     "select": "single",
     "select_key": "index"
    },
    {
     "id": "modem-ifaces",
     "type": "table",
     "title": "蜂窝网口",
     "sub": "蜂窝模块建出的网络接口，5 秒刷新",
     "load": "modem",
     "data_path": "interfaces",
     "page_size": 10,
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
     "sub": "连接会先保存 APN，再拨号；选中模块后自动带入",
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
     "result_title": "结果",
     "display": "drawer",
     "trigger": "APN 与拨号",
     "default_from_sel": {
      "modem": "index"
     }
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
     "sub": "状态每 5 秒刷新；上电/断电立即生效",
     "load": "ble",
     "data_path": "adapters",
     "page_size": 10,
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
       "confirm": "打开 $row.name？"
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
       "confirm": "关闭 $row.name？"
      }
     ],
     "empty": "没有蓝牙适配器",
     "select": "single",
     "select_key": "hci"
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
     "page_size": 10,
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
     "sub": "来自 /dev/i2c-*；选中一条总线后在下方扫描从机地址",
     "load": "i2c",
     "data_path": "buses",
     "page_size": 10,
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
     "empty": "没有 I2C 总线",
     "select": "single",
     "select_key": "bus"
    },
    {
     "id": "i2c-scan",
     "type": "table",
     "title": "地址扫描",
     "sub": "选中上方总线后扫描从机地址；需要 i2cdetect",
     "load": "i2c",
     "data_path": "addresses",
     "page_size": 10,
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
       "format": "tag",
       "phone_hide": true
      }
     ],
     "empty": "先在上方选择一条总线，再查看扫描结果（需要 i2cdetect）",
     "requires_sel": true,
     "load_params": {
      "bus": "$sel.bus"
     }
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
     "sub": "/dev/spidev*，按总线和片选编号",
     "load": "spi",
     "data_path": "devices",
     "page_size": 10,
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
     "sub": "/sys/class/spi_master 下的控制器与驱动",
     "load": "spi",
     "data_path": "masters",
     "page_size": 10,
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
  },
  {
   "id": "serial",
   "label": "串口",
   "cards": [
    {
     "id": "serial-console",
     "type": "stream",
     "title": "串口控制台",
     "sub": "默认按已保存的串口配置打开；关闭「使用配置参数」可按下方参数覆盖。回车发送（默认单回车，可切 CRLF）；HEX 只影响显示",
     "load": "serial",
     "data_path": "ports",
     "filter": {
      "key": "path",
      "options_from": "ports",
      "option_label": "label",
      "option_value": "path",
      "auto_first": true,
      "placeholder": "选择串口"
     },
     "fields": [
      {
       "key": "mode",
       "label": "模式",
       "type": "select",
       "default": "normal",
       "options": [
        {
         "label": "读写",
         "value": "normal"
        },
        {
         "label": "只读监听",
         "value": "monitor"
        },
        {
         "label": "强制接管",
         "value": "takeover"
        }
       ]
      },
      {
       "key": "baud",
       "label": "波特率",
       "type": "select",
       "default": 115200,
       "options": [
        {
         "label": "1200",
         "value": 1200
        },
        {
         "label": "2400",
         "value": 2400
        },
        {
         "label": "4800",
         "value": 4800
        },
        {
         "label": "9600",
         "value": 9600
        },
        {
         "label": "19200",
         "value": 19200
        },
        {
         "label": "38400",
         "value": 38400
        },
        {
         "label": "57600",
         "value": 57600
        },
        {
         "label": "115200",
         "value": 115200
        },
        {
         "label": "230400",
         "value": 230400
        },
        {
         "label": "460800",
         "value": 460800
        },
        {
         "label": "921600",
         "value": 921600
        }
       ]
      },
      {
       "key": "data_bits",
       "label": "数据位",
       "type": "select",
       "default": 8,
       "options": [
        {
         "label": "5",
         "value": 5
        },
        {
         "label": "6",
         "value": 6
        },
        {
         "label": "7",
         "value": 7
        },
        {
         "label": "8",
         "value": 8
        }
       ]
      },
      {
       "key": "parity",
       "label": "校验",
       "type": "select",
       "default": "N",
       "options": [
        {
         "label": "无 N",
         "value": "N"
        },
        {
         "label": "偶 E",
         "value": "E"
        },
        {
         "label": "奇 O",
         "value": "O"
        }
       ]
      },
      {
       "key": "stop_bits",
       "label": "停止位",
       "type": "select",
       "default": 1,
       "options": [
        {
         "label": "1",
         "value": 1
        },
        {
         "label": "2",
         "value": 2
        }
       ]
      },
      {
       "key": "use_config",
       "label": "使用配置参数",
       "type": "switch",
       "default": true
      },
      {
       "key": "readonly",
       "label": "只读",
       "type": "switch"
      },
      {
       "key": "crlf",
       "label": "行尾 CRLF",
       "type": "switch"
      }
     ],
     "stream": {
      "op": "serial_open",
      "write": true,
      "readonly_when": {
       "field": "mode",
       "equals": "monitor"
      },
      "confirm_when": {
       "field": "mode",
       "equals": "takeover",
       "text": "强制接管会断开该串口上现有的会话，确定继续？"
      }
     },
     "empty": "选择串口后点「连接」"
    },
    {
     "id": "serial-config",
     "type": "table",
     "title": "串口配置",
     "sub": "已配置端口的别名、参数与收发计数；每 5 秒刷新",
     "load": "serial",
     "data_path": "config",
     "page_size": 10,
     "refresh_ms": 5000,
     "action_width": 150,
     "columns": [
      {
       "key": "alias",
       "label": "别名",
       "width": 120
      },
      {
       "key": "path",
       "label": "路径",
       "min_width": 180,
       "format": "mono"
      },
      {
       "key": "enabled",
       "label": "状态",
       "width": 80,
       "format": "tag"
      },
      {
       "key": "params",
       "label": "参数",
       "width": 130
      },
      {
       "key": "rx",
       "label": "RX",
       "width": 90,
       "format": "bytes",
       "phone_hide": true
      },
      {
       "key": "tx",
       "label": "TX",
       "width": 90,
       "format": "bytes",
       "phone_hide": true
      }
     ],
     "actions": [
      {
       "label": "启用",
       "op": "serial_config_save",
       "params": {
        "path": "$row.path",
        "enabled": true
       },
       "when": {
        "field": "enabled",
        "equals": false
       }
      },
      {
       "label": "禁用",
       "op": "serial_config_save",
       "params": {
        "path": "$row.path",
        "enabled": false
       },
       "when": {
        "field": "enabled",
        "equals": true
       }
      },
      {
       "label": "删除",
       "op": "serial_config_delete",
       "params": {
        "path": "$row.path"
       },
       "danger": true,
       "confirm": "删除 $row.path 的串口配置？"
      }
     ],
     "empty": "还没有配置串口，可在下方添加",
     "select": "single",
     "select_key": "path"
    },
    {
     "id": "serial-config-form",
     "type": "form",
     "title": "添加或修改串口配置",
     "sub": "选择端口后填写别名和通信参数；同一路径再次保存会覆盖原配置；选中配置行后预填路径",
     "load": "serial",
     "fields": [
      {
       "key": "path",
       "label": "串口",
       "type": "select",
       "required": true,
       "options_from": "ports",
       "option_label": "label",
       "option_value": "path",
       "placeholder": "选择串口"
      },
      {
       "key": "alias",
       "label": "别名",
       "type": "text",
       "placeholder": "设备内唯一，可留空"
      },
      {
       "key": "enabled",
       "label": "启用",
       "type": "switch",
       "default": true
      },
      {
       "key": "baud",
       "label": "波特率",
       "type": "select",
       "default": 115200,
       "options": [
        {
         "label": "1200",
         "value": 1200
        },
        {
         "label": "2400",
         "value": 2400
        },
        {
         "label": "4800",
         "value": 4800
        },
        {
         "label": "9600",
         "value": 9600
        },
        {
         "label": "19200",
         "value": 19200
        },
        {
         "label": "38400",
         "value": 38400
        },
        {
         "label": "57600",
         "value": 57600
        },
        {
         "label": "115200",
         "value": 115200
        },
        {
         "label": "230400",
         "value": 230400
        },
        {
         "label": "460800",
         "value": 460800
        },
        {
         "label": "921600",
         "value": 921600
        }
       ]
      },
      {
       "key": "data_bits",
       "label": "数据位",
       "type": "select",
       "default": 8,
       "options": [
        {
         "label": "5",
         "value": 5
        },
        {
         "label": "6",
         "value": 6
        },
        {
         "label": "7",
         "value": 7
        },
        {
         "label": "8",
         "value": 8
        }
       ]
      },
      {
       "key": "parity",
       "label": "校验",
       "type": "select",
       "default": "N",
       "options": [
        {
         "label": "无 N",
         "value": "N"
        },
        {
         "label": "偶 E",
         "value": "E"
        },
        {
         "label": "奇 O",
         "value": "O"
        }
       ]
      },
      {
       "key": "stop_bits",
       "label": "停止位",
       "type": "select",
       "default": 1,
       "options": [
        {
         "label": "1",
         "value": 1
        },
        {
         "label": "2",
         "value": 2
        }
       ]
      }
     ],
     "submit": "serial_config_save",
     "submit_text": "保存",
     "show_result": true,
     "result_title": "配置结果",
     "display": "drawer",
     "trigger": "添加/修改配置",
     "default_from_sel": {
      "path": "path"
     }
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    rt_plugin_meta_sysop_dev::id,
        rt_plugin_meta_sysop_dev::name,
        rt_plugin_meta_sysop_dev::version,
        rt_plugin_meta_sysop_dev::description,
    kUi,
    kOps,
    rt_plugin_meta_sysop_dev::arch,
    nullptr,
    rt_plugin_meta_sysop_dev::default_enabled,
    __DATE__,
};


// ---------------------------------------------------------------- 串口配置
//
// 配置落在插件自己的数据目录（host->data_dir()/serial.json），管理台通过
// serial / serial_config_save / serial_config_delete 读写；控制台按配置参数
// 打开串口，也支持只读监听与强制接管（由 agent 建流并管理会话）。
std::string g_data_dir;
std::mutex g_serial_mu;

struct SerialCfg {
    std::string path;
    std::string alias;
    bool enabled = true;
    int baud = 115200;
    int data_bits = 8;
    char parity = 'N';
    int stop_bits = 1;
    long long updated_ms = 0;
};

json serialEnvelope(const char* op, json data) {
    json out;
    out["ok"] = true;
    out["op"] = op;
    out["data"] = std::move(data);
    return out;
}

json serialFail(const char* op, const std::string& err) {
    json out;
    out["ok"] = false;
    out["op"] = op;
    out["error"] = err;
    return out;
}

std::string trimS(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

bool validSerialPath(const std::string& p) {
    if (p.empty() || p.size() > 255 || p.find("..") != std::string::npos) return false;
    return p.rfind("/dev/tty", 0) == 0 || p.rfind("/dev/serial/", 0) == 0 ||
           p.rfind("/dev/rfcomm", 0) == 0 || p.rfind("/dev/pts/", 0) == 0;
}

bool validSerialAlias(const std::string& a) {
    if (a.empty()) return true;
    if (a.size() > 32) return false;
    for (unsigned char c : a)
        if (!(isalnum(c) || c == '_' || c == '-')) return false;
    return true;
}

bool validSerialBaud(int b) {
    static const int kOk[] = {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600};
    for (int v : kOk)
        if (v == b) return true;
    return false;
}

std::string parityStr(char p) {
    return std::string(1, p == 'E' ? 'E' : p == 'O' ? 'O' : 'N');
}

char parityChar(const std::string& s) {
    if (s == "E" || s == "e") return 'E';
    if (s == "O" || s == "o") return 'O';
    return 'N';
}

std::string serialParamsText(const SerialCfg& c) {
    return std::to_string(c.baud) + " " + std::to_string(c.data_bits) + parityStr(c.parity) +
           std::to_string(c.stop_bits);
}

std::string serialCfgFile() {
    return g_data_dir.empty() ? std::string() : g_data_dir + "/serial.json";
}

bool readSerialCfgLocked(std::vector<SerialCfg>& out) {
    out.clear();
    std::string f = serialCfgFile();
    if (f.empty()) return false;
    std::ifstream in(f.c_str(), std::ios::in | std::ios::binary);
    if (!in) return true;
    std::string body;
    char buf[4096];
    while (in.good()) {
        in.read(buf, sizeof(buf));
        body.append(buf, (size_t)in.gcount());
    }
    in.close();
    if (body.empty()) return true;
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded()) return false;
    json items = json::array();
    if (j.is_object() && j.contains("items") && j["items"].is_array()) items = j["items"];
    else if (j.is_array()) items = j;
    for (auto& it : items) {
        if (!it.is_object()) continue;
        SerialCfg c;
        if (!it.contains("path") || !it["path"].is_string()) continue;
        c.path = it["path"].get<std::string>();
        if (!validSerialPath(c.path)) continue;
        if (it.contains("alias") && it["alias"].is_string()) c.alias = it["alias"].get<std::string>();
        if (it.contains("enabled") && it["enabled"].is_boolean()) c.enabled = it["enabled"].get<bool>();
        if (it.contains("baud") && it["baud"].is_number_integer()) c.baud = it["baud"].get<int>();
        if (it.contains("data_bits") && it["data_bits"].is_number_integer()) c.data_bits = it["data_bits"].get<int>();
        if (it.contains("parity") && it["parity"].is_string()) c.parity = parityChar(it["parity"].get<std::string>());
        if (it.contains("stop_bits") && it["stop_bits"].is_number_integer()) c.stop_bits = it["stop_bits"].get<int>();
        if (it.contains("updated_ms") && it["updated_ms"].is_number_integer()) c.updated_ms = it["updated_ms"].get<long long>();
        if (!validSerialBaud(c.baud)) c.baud = 115200;
        if (c.data_bits < 5 || c.data_bits > 8) c.data_bits = 8;
        if (c.stop_bits != 1 && c.stop_bits != 2) c.stop_bits = 1;
        out.push_back(c);
    }
    std::sort(out.begin(), out.end(), [](const SerialCfg& a, const SerialCfg& b) { return a.path < b.path; });
    return true;
}

bool writeSerialCfgLocked(const std::vector<SerialCfg>& v) {
    std::string f = serialCfgFile();
    if (f.empty()) return false;
    json items = json::array();
    for (const auto& c : v) {
        json j;
        j["path"] = c.path;
        j["alias"] = c.alias;
        j["enabled"] = c.enabled;
        j["baud"] = c.baud;
        j["data_bits"] = c.data_bits;
        j["parity"] = parityStr(c.parity);
        j["stop_bits"] = c.stop_bits;
        j["updated_ms"] = c.updated_ms;
        items.push_back(j);
    }
    json doc;
    doc["items"] = items;
    std::string tmp = f + ".tmp";
    std::ofstream out(tmp.c_str(), std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out) return false;
    out << doc.dump(2) << "\n";
    out.flush();
    if (!out.good()) {
        out.close();
        unlink(tmp.c_str());
        return false;
    }
    out.close();
    if (rename(tmp.c_str(), f.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::vector<std::string> listDevDir(const std::string& dir) {
    std::vector<std::string> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        out.push_back(n);
    }
    closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

bool readTtyCountersS(const std::string& want, unsigned long long& rx, unsigned long long& tx) {
    int port = -1;
    if (want.size() > 6 && want.compare(0, 6, "ttySTM") == 0) port = atoi(want.c_str() + 6);
    else if (want.size() > 4 && want.compare(0, 4, "ttyS") == 0) port = atoi(want.c_str() + 4);
    DIR* d = opendir("/proc/tty/driver");
    if (!d) return false;
    bool found = false;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        std::ifstream in(std::string("/proc/tty/driver/") + e->d_name);
        std::string line;
        while (std::getline(in, line)) {
            bool match = false;
            if (port >= 0) {
                int n = -1;
                if (sscanf(line.c_str(), "%d:", &n) == 1 && n == port) match = true;
            }
            else if (line.find(want) != std::string::npos) {
                match = true;
            }
            if (!match) continue;
            size_t p1 = line.find("tx:"), p2 = line.find("rx:");
            if (p1 != std::string::npos) sscanf(line.c_str() + p1, "tx:%llu", &tx);
            if (p2 != std::string::npos) sscanf(line.c_str() + p2, "rx:%llu", &rx);
            found = true;
        }
    }
    closedir(d);
    return found;
}

json rawSerialPorts() {
    json ports = json::array();
    std::set<std::string> seen;
    auto addPort = [&](const std::string& path, const std::string& name) {
        if (seen.count(path)) return;
        seen.insert(path);
        json p;
        p["path"] = path;
        p["name"] = name;
        std::string driver;
        char buf[512] = {0};
        std::string link = "/sys/class/tty/" + name + "/device/driver";
        ssize_t n = readlink(link.c_str(), buf, sizeof(buf) - 1);
        if (n > 0) {
            std::string t(buf, (size_t)n);
            size_t slash = t.find_last_of('/');
            driver = slash == std::string::npos ? t : t.substr(slash + 1);
        }
        p["driver"] = driver;
        std::string base = name;
        char rp[PATH_MAX];
        if (realpath(path.c_str(), rp)) {
            std::string r(rp);
            size_t pos = r.find_last_of('/');
            if (pos != std::string::npos) base = r.substr(pos + 1);
        }
        unsigned long long rx = 0, tx = 0;
        readTtyCountersS(base, rx, tx);
        p["rx"] = rx;
        p["tx"] = tx;
        p["present"] = true;
        p["configured"] = false;
        p["alias"] = "";
        p["enabled"] = true;
        p["baud"] = 115200;
        p["data_bits"] = 8;
        p["parity"] = "N";
        p["stop_bits"] = 1;
        ports.push_back(p);
    };

    static const char* kPrefixes[] = {"/dev/ttyS", "/dev/ttyUSB", "/dev/ttyACM", "/dev/ttyAMA",
                                      "/dev/ttyXRUSB", "/dev/rfcomm"};
    std::vector<std::string> devs = listDevDir("/dev");
    for (size_t i = 0; i < devs.size(); ++i) {
        std::string full = std::string("/dev/") + devs[i];
        for (size_t k = 0; k < sizeof(kPrefixes) / sizeof(kPrefixes[0]); ++k) {
            if (full.rfind(kPrefixes[k], 0) == 0) {
                addPort(full, devs[i]);
                break;
            }
        }
    }
    if (getenv("RTUNNEL_SERIAL_ALLOW_PTS") != nullptr) {
        std::vector<std::string> ptss = listDevDir("/dev/pts");
        for (size_t i = 0; i < ptss.size(); ++i) {
            if (ptss[i].empty() || !isdigit((unsigned char)ptss[i][0])) continue;
            addPort("/dev/pts/" + ptss[i], "pts/" + ptss[i]);
        }
    }
    std::sort(ports.begin(), ports.end(), [](const json& a, const json& b) {
        return a.value("path", std::string()) < b.value("path", std::string());
    });
    return ports;
}

json serialListDataLocked() {
    std::vector<SerialCfg> cfgs;
    readSerialCfgLocked(cfgs);
    std::map<std::string, SerialCfg> cfgByPath;
    for (const auto& c : cfgs) cfgByPath[c.path] = c;
    json ports = rawSerialPorts();
    std::map<std::string, std::pair<unsigned long long, unsigned long long>> counters;
    for (auto& p : ports) {
        std::string path = p.value("path", std::string());
        unsigned long long rx = 0, tx = 0;
        if (p.contains("rx") && p["rx"].is_number_unsigned()) rx = p["rx"].get<unsigned long long>();
        if (p.contains("tx") && p["tx"].is_number_unsigned()) tx = p["tx"].get<unsigned long long>();
        counters[path] = {rx, tx};
        auto it = cfgByPath.find(path);
        if (it != cfgByPath.end()) {
            const SerialCfg& c = it->second;
            p["configured"] = true;
            p["alias"] = c.alias;
            p["enabled"] = c.enabled;
            p["baud"] = c.baud;
            p["data_bits"] = c.data_bits;
            p["parity"] = parityStr(c.parity);
            p["stop_bits"] = c.stop_bits;
        }
        std::string alias = p.value("alias", std::string());
        p["label"] = alias.empty() ? path : alias + " · " + path;
    }
    std::set<std::string> inPorts;
    for (const auto& p : ports) inPorts.insert(p.value("path", std::string()));
    for (const auto& c : cfgs) {
        if (inPorts.count(c.path)) continue;
        json p;
        p["path"] = c.path;
        p["name"] = "";
        p["driver"] = "";
        p["rx"] = 0;
        p["tx"] = 0;
        p["present"] = false;
        p["configured"] = true;
        p["alias"] = c.alias;
        p["enabled"] = c.enabled;
        p["baud"] = c.baud;
        p["data_bits"] = c.data_bits;
        p["parity"] = parityStr(c.parity);
        p["stop_bits"] = c.stop_bits;
        p["label"] = c.alias.empty() ? c.path : c.alias + " · " + c.path;
        ports.push_back(p);
    }
    std::sort(ports.begin(), ports.end(), [](const json& a, const json& b) {
        return a.value("path", std::string()) < b.value("path", std::string());
    });
    json config = json::array();
    for (const auto& c : cfgs) {
        json row;
        row["path"] = c.path;
        row["alias"] = c.alias;
        row["enabled"] = c.enabled;
        row["baud"] = c.baud;
        row["data_bits"] = c.data_bits;
        row["parity"] = parityStr(c.parity);
        row["stop_bits"] = c.stop_bits;
        row["params"] = serialParamsText(c);
        auto ci = counters.find(c.path);
        row["rx"] = ci == counters.end() ? 0ULL : ci->second.first;
        row["tx"] = ci == counters.end() ? 0ULL : ci->second.second;
        row["present"] = inPorts.count(c.path) > 0;
        row["updated_ms"] = c.updated_ms;
        config.push_back(row);
    }
    json d;
    d["ports"] = ports;
    d["config"] = config;
    d["count"] = (long long)ports.size();
    return d;
}

json serialList() {
    std::lock_guard<std::mutex> lk(g_serial_mu);
    if (serialCfgFile().empty()) {
        // 未初始化时仍返回当前枚举，配置字段为空
        json d = serialListDataLocked();
        return serialEnvelope("serial", d);
    }
    return serialEnvelope("serial", serialListDataLocked());
}

bool jsonIntField(const json& p, const char* k, int& out, bool& bad) {
    if (!p.contains(k)) return false;
    const json& v = p[k];
    if (v.is_number_integer()) { out = v.get<int>(); return true; }
    if (v.is_number_unsigned()) { out = (int)v.get<unsigned long long>(); return true; }
    bad = true;
    return false;
}

json serialConfigSave(const json& p) {
    std::string path = p.contains("path") && p["path"].is_string() ? trimS(p["path"].get<std::string>()) : std::string();
    if (!validSerialPath(path)) return serialFail("serial_config_save", "串口路径不合法");
    std::lock_guard<std::mutex> lk(g_serial_mu);
    std::vector<SerialCfg> cfgs;
    if (!readSerialCfgLocked(cfgs)) return serialFail("serial_config_save", "串口配置读取失败");
    SerialCfg c;
    bool exists = false;
    for (const auto& one : cfgs) {
        if (one.path == path) { c = one; exists = true; break; }
    }
    c.path = path;
    if (p.contains("alias")) {
        if (!p["alias"].is_string()) return serialFail("serial_config_save", "别名格式不正确");
        std::string alias = trimS(p["alias"].get<std::string>());
        if (!validSerialAlias(alias)) return serialFail("serial_config_save", "别名只能包含字母、数字、下划线和短横线，最多 32 个字符");
        for (const auto& one : cfgs) {
            if (one.path != path && !alias.empty() && one.alias == alias)
                return serialFail("serial_config_save", "别名已被其他串口使用");
        }
        c.alias = alias;
    }
    if (p.contains("enabled")) {
        if (!p["enabled"].is_boolean()) return serialFail("serial_config_save", "enabled 必须是布尔值");
        c.enabled = p["enabled"].get<bool>();
    }
    bool bad = false;
    int iv = 0;
    if (jsonIntField(p, "baud", iv, bad)) {
        if (!validSerialBaud(iv)) return serialFail("serial_config_save", "不支持的波特率");
        c.baud = iv;
    }
    else if (bad) return serialFail("serial_config_save", "波特率格式不正确");
    bad = false;
    if (jsonIntField(p, "data_bits", iv, bad)) {
        if (iv < 5 || iv > 8) return serialFail("serial_config_save", "数据位只能是 5–8");
        c.data_bits = iv;
    }
    else if (bad) return serialFail("serial_config_save", "数据位格式不正确");
    if (p.contains("parity")) {
        if (!p["parity"].is_string()) return serialFail("serial_config_save", "校验位格式不正确");
        std::string par = p["parity"].get<std::string>();
        if (par != "N" && par != "E" && par != "O") return serialFail("serial_config_save", "校验位只能是 N/E/O");
        c.parity = parityChar(par);
    }
    bad = false;
    if (jsonIntField(p, "stop_bits", iv, bad)) {
        if (iv != 1 && iv != 2) return serialFail("serial_config_save", "停止位只能是 1 或 2");
        c.stop_bits = iv;
    }
    else if (bad) return serialFail("serial_config_save", "停止位格式不正确");
    c.updated_ms = (long long)time(NULL) * 1000;
    if (exists) {
        for (auto& one : cfgs) {
            if (one.path == path) { one = c; break; }
        }
    }
    else {
        cfgs.push_back(c);
    }
    std::sort(cfgs.begin(), cfgs.end(), [](const SerialCfg& a, const SerialCfg& b) { return a.path < b.path; });
    if (!writeSerialCfgLocked(cfgs)) return serialFail("serial_config_save", "串口配置写入失败");
    json d;
    d["saved"] = true;
    d["path"] = c.path;
    d["alias"] = c.alias;
    d["enabled"] = c.enabled;
    d["baud"] = c.baud;
    d["data_bits"] = c.data_bits;
    d["parity"] = parityStr(c.parity);
    d["stop_bits"] = c.stop_bits;
    d["params"] = serialParamsText(c);
    d["text"] = "已保存 " + c.path + (c.alias.empty() ? "" : " (" + c.alias + ")") + " · " +
                serialParamsText(c) + (c.enabled ? " · 启用" : " · 禁用");
    return serialEnvelope("serial_config_save", d);
}

json serialConfigDelete(const json& p) {
    std::string path = p.contains("path") && p["path"].is_string() ? trimS(p["path"].get<std::string>()) : std::string();
    if (path.empty()) return serialFail("serial_config_delete", "缺少串口路径");
    std::lock_guard<std::mutex> lk(g_serial_mu);
    std::vector<SerialCfg> cfgs;
    if (!readSerialCfgLocked(cfgs)) return serialFail("serial_config_delete", "串口配置读取失败");
    size_t oldn = cfgs.size();
    cfgs.erase(std::remove_if(cfgs.begin(), cfgs.end(), [&](const SerialCfg& c) { return c.path == path; }),
               cfgs.end());
    if (cfgs.size() == oldn) return serialFail("serial_config_delete", "串口配置不存在");
    if (!writeSerialCfgLocked(cfgs)) return serialFail("serial_config_delete", "串口配置写入失败");
    json d;
    d["deleted"] = true;
    d["path"] = path;
    return serialEnvelope("serial_config_delete", d);
}

bool findSerialCfg(const std::string& path, const std::string& alias, SerialCfg& out) {
    std::lock_guard<std::mutex> lk(g_serial_mu);
    std::vector<SerialCfg> cfgs;
    if (!readSerialCfgLocked(cfgs)) return false;
    if (!path.empty()) {
        for (const auto& c : cfgs) if (c.path == path) { out = c; return true; }
    }
    if (!alias.empty()) {
        for (const auto& c : cfgs) if (!c.alias.empty() && c.alias == alias) { out = c; return true; }
    }
    // 也允许直接拿别名当路径/目标传入
    if (!path.empty()) {
        for (const auto& c : cfgs) if (!c.alias.empty() && c.alias == path) { out = c; return true; }
    }
    return false;
}

json serialOpenSpec(const json& p) {
    std::string path = p.contains("path") && p["path"].is_string() ? trimS(p["path"].get<std::string>()) : std::string();
    std::string alias = p.contains("alias") && p["alias"].is_string() ? trimS(p["alias"].get<std::string>()) : std::string();
    SerialCfg cfg;
    bool hasCfg = findSerialCfg(path, alias, cfg);
    if (hasCfg) path = cfg.path;
    if (!validSerialPath(path)) return json{{"ok", false}, {"error", "串口不存在或已移除"}};
    json raw = rawSerialPorts();
    bool present = false;
    for (auto& one : raw) {
        if (one.value("path", std::string()) == path) { present = true; break; }
    }
    if (!present && !hasCfg) return json{{"ok", false}, {"error", "串口不存在或已移除"}};
    if (hasCfg && !cfg.enabled) return json{{"ok", false}, {"error", "串口已禁用"}};

    std::string mode = p.contains("mode") && p["mode"].is_string() ? p["mode"].get<std::string>() : "normal";
    bool monitor = mode == "monitor" || (p.contains("monitor") && p["monitor"].is_boolean() && p["monitor"].get<bool>());
    bool takeover = mode == "takeover" || (p.contains("takeover") && p["takeover"].is_boolean() && p["takeover"].get<bool>());
    if (monitor && takeover) return json{{"ok", false}, {"error", "monitor 与 takeover 不能同时使用"}};
    bool readonly = (p.contains("readonly") && p["readonly"].is_boolean() && p["readonly"].get<bool>()) || monitor;
    bool use_config = true;
    if (p.contains("use_config") && p["use_config"].is_boolean()) use_config = p["use_config"].get<bool>();

    long long baud = hasCfg && use_config ? cfg.baud : 115200;
    int data_bits = hasCfg && use_config ? cfg.data_bits : 8;
    char parity = hasCfg && use_config ? cfg.parity : 'N';
    int stop_bits = hasCfg && use_config ? cfg.stop_bits : 1;
    if (!(hasCfg && use_config)) {
        bool bad = false;
        int iv = 0;
        if (jsonIntField(p, "baud", iv, bad)) baud = iv;
        else if (bad) return json{{"ok", false}, {"error", "波特率格式不正确"}};
        bad = false;
        if (jsonIntField(p, "data_bits", iv, bad)) data_bits = iv;
        else if (bad) return json{{"ok", false}, {"error", "数据位格式不正确"}};
        if (p.contains("parity") && p["parity"].is_string()) parity = parityChar(p["parity"].get<std::string>());
        bad = false;
        if (jsonIntField(p, "stop_bits", iv, bad)) stop_bits = iv;
        else if (bad) return json{{"ok", false}, {"error", "停止位格式不正确"}};
    }
    if (baud < 0 || baud > 100000000 || !validSerialBaud((int)baud))
        return json{{"ok", false}, {"error", "不支持的波特率"}};
    if (data_bits < 5 || data_bits > 8) return json{{"ok", false}, {"error", "数据位只能是 5–8"}};
    if (parity != 'N' && parity != 'E' && parity != 'O')
        return json{{"ok", false}, {"error", "校验位只能是 N/E/O"}};
    if (stop_bits != 1 && stop_bits != 2) return json{{"ok", false}, {"error", "停止位只能是 1 或 2"}};

    json out;
    out["ok"] = true;
    out["kind"] = "tty";
    out["path"] = path;
    out["baud"] = (long long)baud;
    out["data_bits"] = data_bits;
    out["parity"] = parityStr(parity);
    out["stop_bits"] = stop_bits;
    out["readonly"] = readonly;
    out["monitor"] = monitor;
    out["takeover"] = takeover;
    return out;
}

json runDevPlugin(const std::string& op, const json& p) {
    if (op == "serial") return serialList();
    if (op == "serial_config_save") return serialConfigSave(p);
    if (op == "serial_config_delete") return serialConfigDelete(p);
    return rtsysop::runGroupDev(op, p);
}
} // namespace

extern "C" {

__attribute__((visibility("default"))) const rt_plugin_desc* rt_plugin_entry(void) {
    return &kDesc;
}

__attribute__((visibility("default"))) int rt_plugin_init(const rt_host_api* host) {
    g_data_dir = (host && host->data_dir) ? host->data_dir() : "";
    return 0;
}

RT_PLUGIN_INVOKE(runDevPlugin, "外设返回异常")

__attribute__((visibility("default"))) void rt_plugin_free(char* s) {
    free(s);
}

// 流式 op：只返回“打开什么”，真正的 fd 由 agent 建，插件不持有进程/fd。
__attribute__((visibility("default"))) char* rt_plugin_stream(const char* op, const char* params_json) {
    json p = params_json ? json::parse(params_json, nullptr, false) : json::object();
    if (p.is_discarded() || !p.is_object()) p = json::object();
    std::string name = op ? op : "";
    if (name != "serial_open") return rtplugin::reply(json{{"ok", false}, {"error", "不支持的流操作"}});
    return rtplugin::reply(serialOpenSpec(p));
}

} // extern "C"

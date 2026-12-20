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

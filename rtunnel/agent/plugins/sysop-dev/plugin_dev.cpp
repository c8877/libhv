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
     "columns": [
      {
       "key": "bus",
       "label": "总线",
       "width": 80
      },
      {
       "key": "dev",
       "label": "设备",
       "width": 80
      },
      {
       "key": "vendor_id",
       "label": "VID",
       "width": 90,
       "format": "mono"
      },
      {
       "key": "product_id",
       "label": "PID",
       "width": 90,
       "format": "mono"
      },
      {
       "key": "product",
       "label": "名称",
       "min_width": 200
      }
     ]
    }
   ]
  },
  {
   "id": "gpio",
   "label": "GPIO",
   "cards": [
    {
     "id": "gpio-table",
     "type": "table",
     "title": "GPIO",
     "load": "gpio",
     "data_path": "chips",
     "page_size": 15,
     "columns": [
      {
       "key": "name",
       "label": "芯片",
       "width": 110,
       "format": "mono"
      },
      {
       "key": "label",
       "label": "标签",
       "min_width": 140
      },
      {
       "key": "base",
       "label": "起始",
       "width": 80
      },
      {
       "key": "ngpio",
       "label": "线数",
       "width": 80
      },
      {
       "key": "held",
       "label": "占用",
       "width": 80
      }
     ]
    }
   ]
  },
  {
   "id": "i2c",
   "label": "I2C",
   "cards": [
    {
     "id": "i2c-table",
     "type": "table",
     "title": "I2C 总线",
     "load": "i2c",
     "data_path": "buses",
     "page_size": 12,
     "columns": [
      {
       "key": "bus",
       "label": "总线",
       "width": 80,
       "format": "mono"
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
     ]
    }
   ]
  }
 ]
})JSON";

const rt_plugin_desc kDesc = {
    RT_PLUGIN_ABI,
    "sysop-dev",
    "外设",
    "1.2.1",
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

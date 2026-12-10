# 外设

USB、GPIO、Wi-Fi、4G、蓝牙、I2C、SPI 的状态读取与配置。

## 操作

| op | 权限 | 说明 |
|---|---|---|
| `usb` | 读 | lsusb 设备列表 |
| `gpio` | 读 | gpiochip 与线号 |
| `gpio_read` | 写 | 读取某条线电平 |
| `gpio_apply` | 写 | 设置方向与电平 |
| `gpio_release` | 写 | 释放占用的线 |
| `wpa` | 读 | wpa_cli 状态 |
| `wifi` | 读 | 扫描周边 AP |
| `wifi_set` | 写 | 连接/断开 Wi-Fi |
| `modem` | 读 | ModemManager 状态 |
| `modem_set` | 写 | APN/拨号配置 |
| `ble` | 读 | 蓝牙适配器与已配对设备 |
| `ble_set` | 写 | 扫描/连接/断开 |
| `i2c` | 读 | i2c-bus 列表与地址扫描 |
| `spi` | 读 | spidev 设备 |

## 调用路径

```
管理台 / 本地页
      │  POST /api/v1/agents/<devid>/plugin
      │  {"op":"plugin_call","params":{"id":"sysop-dev","op":"<op>","params":{...}}}
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysop-dev.so)
                                        │
                                        ├─ 只读：直接执行
                                        └─ 需 root：unix socket ──► rtunnel-agent-root
                                                                     （再做一次参数校验）
```

## 权限与提权

- GPIO 的读写在 helper 里用 libgpiod，占用后必须 `gpio_release`，否则下次 apply 会 busy。
- Wi-Fi/4G/蓝牙的写操作通过 helper 或网络管理服务完成；没有硬件时返回「未检测到」而不是报错。
- I2C 扫描会短暂占用总线，正在使用设备的场景请先停业务。

## 示例

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"sysop-dev","op":"usb","params":{}}}' \
  "$RT/api/v1/agents/mp135/plugin"
```

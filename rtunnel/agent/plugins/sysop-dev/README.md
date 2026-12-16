# 外设

USB、GPIO、Wi-Fi、4G、蓝牙、I2C、SPI 的状态读取与配置，以及串口配置与控制台。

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
| `serial` | 读 | 发现的串口、已保存配置与收发计数 |
| `serial_config_save` | 写 | 保存串口别名、启停与 波特率/数据位/校验/停止位 |
| `serial_config_delete` | 写 | 删除串口配置 |
| `serial_open` | 写（流） | 串口控制台：普通读写、只读监听或强制接管，使用已保存的配置参数 |

串口配置保存在插件数据目录的 `serial.json`，按路径唯一；同一路径再次保存会覆盖。
控制台打开已配置端口时默认使用保存的串口参数（可关闭「使用配置参数」覆盖）；
未配置的端口按请求参数打开。

## 调用路径

```
管理台 / 本地页
      │  POST /api/v1/agents/<devid>/plugin
      │  {"op":"plugin_call","params":{"id":"sysop-dev","op":"<op>","params":{...}}}
      ▼
rtunnel-relay ──► rtunnel-agent ──► dlopen(libsysop-dev.so)
                                        │
                                        ├─ 只读：直接执行
                                        ├─ 配置：写入插件 data_dir
                                        └─ 需 root：unix socket ──► rtunnel-agent-root
                                                                     （再做一次参数校验）
```

## 权限与提权

- GPIO 的读写在 helper 里用 libgpiod，占用后必须 `gpio_release`，否则下次 apply 会 busy。
- Wi-Fi/4G/蓝牙的写操作通过 helper 或网络管理服务完成；没有硬件时返回「未检测到」而不是报错。
- I2C 扫描会短暂占用总线，正在使用设备的场景请先停业务。
- 串口控制台同一端口只允许一个读写会话；只读监听需要已有会话，强制接管会先断开现有会话。

## 示例

```bash
curl -sS -X POST -H "Authorization: Bearer $ATK" -H 'Content-Type: application/json' \
  -d '{"op":"plugin_call","params":{"id":"sysop-dev","op":"usb","params":{}}}' \
  "$RT/api/v1/agents/mp135/plugin"
```

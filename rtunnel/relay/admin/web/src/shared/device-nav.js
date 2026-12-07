// 设备详情的页签与系统运维分组：页面与命令面板共用一份，
// 避免「加了页签但搜不到」这种两处维护的问题。
// keywords 只用于搜索匹配，界面上不显示。

export const DEVICE_TABS = [
  { name: 'overview', label: '概览', icon: 'Odometer', kw: 'overview 状态 总览 cpu 内存 负载' },
  { name: 'storage', label: '存储', icon: 'Coin', kw: 'storage disk 磁盘 分区 挂载' },
  { name: 'file', label: '文件', icon: 'FolderOpened', kw: 'file 文件 目录 上传 下载' },
  { name: 'service', label: '服务', icon: 'SetUp', kw: 'service systemd unit 服务' },
  { name: 'proc', label: '进程', icon: 'List', kw: 'proc 进程 线程 信号' },
  { name: 'sysop', label: '系统运维', icon: 'Tools', kw: 'sysop 运维 诊断 权限 防火墙 用户 外设' },
  { name: 'net', label: '网络', icon: 'Share', kw: 'net 网络 网卡 tcp udp 路由' },
  { name: 'monitor', label: '监控', icon: 'TrendCharts', kw: 'monitor 监控 指标 曲线' },
  { name: 'tty', label: '串口', icon: 'Link', kw: 'tty serial 串口 波特率' },
  { name: 'caps', label: '能力', icon: 'Cpu', kw: 'caps 能力 权限 字典' },
  { name: 'lan', label: '局域网', icon: 'Aim', kw: 'lan 局域网 扫描 nmap' },
]

// 页签的语义分组：11 个平铺很难扫，用分隔线切成「状态 / 数据 / 系统 / 外设 / 信息」
export const TAB_GROUPS = [
  { key: 'state', label: '状态', items: ['overview', 'monitor'] },
  { key: 'data', label: '数据', items: ['storage', 'file', 'service'] },
  { key: 'system', label: '系统', items: ['proc', 'sysop', 'net'] },
  { key: 'periph', label: '外设', items: ['tty', 'lan'] },
  { key: 'meta', label: '信息', items: ['caps'] },
]

// 系统运维内的分组，name 与 SysopPanel 的 el-tab-pane 一致
export const SYSOP_GROUPS = [
  { name: 'host', label: '设备', kw: 'device host 主机名 时间 时区 ntp rtc 电源 重启 关机' },
  { name: 'diag', label: '进程诊断', kw: 'diag strace 诊断 跟踪 进程' },
  { name: 'sysdiag', label: '系统诊断', kw: 'sysdiag 系统诊断 dmesg 日志' },
  { name: 'limits', label: '资源限制', kw: 'limits ulimit 资源 限制 coredump' },
  { name: 'fw', label: '防火墙', kw: 'fw firewall iptables 防火墙' },
  { name: 'net', label: '网络配置', kw: 'net 网络 地址 路由 配置 ping' },
  { name: 'users', label: '用户', kw: 'users 用户 账号 会话' },
  { name: 'dev', label: '外设', kw: 'peripheral 外设 串口 gpio usb 4g wifi 蓝牙 i2c spi' },
]

// 外设分组（在 sysop 的 dev 组内）
export const PERIPHERAL_GROUPS = [
  { name: 'serial', label: '串口', kw: 'serial tty 串口 波特率' },
  { name: 'gpio', label: 'GPIO', kw: 'gpio 引脚 电平' },
  { name: 'usb', label: 'USB', kw: 'usb 设备 vid pid' },
  { name: 'modem', label: '4G', kw: '4g modem 蜂窝 apn 拨号 sim 信号' },
  { name: 'wifi', label: 'Wi-Fi', kw: 'wifi 无线 ssid 扫描 连接' },
  { name: 'ble', label: '蓝牙', kw: 'ble bluetooth 蓝牙 适配器 扫描' },
  { name: 'i2c', label: 'I2C', kw: 'i2c 总线 扫描 地址' },
  { name: 'spi', label: 'SPI', kw: 'spi spidev 片选' },
]

export function tabLabel(name) {
  const t = DEVICE_TABS.find((x) => x.name === name)
  return t ? t.label : name
}

export function sysopLabel(name) {
  const g = SYSOP_GROUPS.find((x) => x.name === name)
  return g ? g.label : name
}

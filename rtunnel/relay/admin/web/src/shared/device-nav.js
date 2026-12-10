// 设备详情的页签与系统运维分组：页面与命令面板共用一份，
// 避免「加了页签但搜不到」这种两处维护的问题。
// keywords 只用于搜索匹配，界面上不显示。
import { SCENARIOS } from './nmap-scenarios.js'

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
  { name: 'plugins', label: '插件', icon: 'Box', kw: 'plugin 插件 扩展 安装 卸载 重载' },
]

// 页签的语义分组：11 个平铺很难扫，用分隔线切成「状态 / 数据 / 系统 / 外设 / 信息」
export const TAB_GROUPS = [
  { key: 'state', label: '状态', items: ['overview', 'monitor'] },
  { key: 'data', label: '数据', items: ['storage', 'file', 'service'] },
  { key: 'system', label: '系统', items: ['proc', 'sysop', 'net', 'plugins'] },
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

// 网络页的子页，NetTab 渲染与 URL 校验共用一份
export const NET_SCOPES = [
  { name: 'nic', label: '网卡' },
  { name: 'tcp', label: 'TCP' },
  { name: 'udp', label: 'UDP' },
  { name: 'unix', label: 'UNIX' },
  { name: 'ipc', label: 'IPC' },
]

// 监控页的分段视图（串口页签走 tab=tty，不在这里）
export const MONITOR_VIEWS = [
  { label: '曲线', value: 'series' },
  { label: '采样配置', value: 'metric' },
]

export function tabLabel(name) {
  const t = DEVICE_TABS.find((x) => x.name === name)
  return t ? t.label : name
}

export function sysopLabel(name) {
  const g = SYSOP_GROUPS.find((x) => x.name === name)
  return g ? g.label : name
}

// ---------------------------------------------------------------- 设备页 URL
// 设备页的所有层级都在 hash 的 query 里，前进/后退才能一层层退回去：
//   tab  主页签（概览省略）        cat  系统运维分组（仅 tab=sysop）
//   peri 外设分组（仅 cat=dev）    sub  子页（网络 scope / 监控视图 / 局域网场景）
//   path 文件管理器当前目录（仅 tab=file）
//   plugin 插件页当前插件（仅 tab=plugins；默认插件不写）
// 默认值不写进 URL；无关层级自动清掉，避免复制链接带上一堆状态。
const TAB_NAMES = new Set(DEVICE_TABS.map((t) => t.name))
const SYSOP_NAMES = new Set(SYSOP_GROUPS.map((g) => g.name))
const PERI_NAMES = new Set(PERIPHERAL_GROUPS.map((g) => g.name))
const NET_NAMES = new Set(NET_SCOPES.map((s) => s.name))
const MONITOR_NAMES = new Set(MONITOR_VIEWS.map((v) => v.value))
const SUB_DEFAULTS = new Set(['nic', 'series', 'access'])
// 插件 id 由插件自己声明，这里只做字符集校验，不校验是否存在
const PLUGIN_ID_RE = /^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$/
const pluginValid = (v) => typeof v === 'string' && PLUGIN_ID_RE.test(v)
export const LAN_TABS = [
  { name: 'access', label: '接入新主机' },
  ...SCENARIOS.map((s) => ({ name: s.id, label: s.label })),
]

function str(v) {
  return typeof v === 'string' ? v : ''
}

function subValid(tab, sub) {
  if (!sub) return false
  if (tab === 'net') return NET_NAMES.has(sub)
  if (tab === 'monitor') return MONITOR_NAMES.has(sub)
  if (tab === 'lan') return sub === 'access' || LAN_TABS.some((t) => t.name === sub)
  return false
}

export function readDeviceNav(query = {}, opts = {}) {
  const isLocal = !!opts.isLocal
  let tab = str(query.tab)
  if (!TAB_NAMES.has(tab) || (isLocal && tab === 'lan')) tab = 'overview'

  const catRaw = str(query.cat)
  const cat = SYSOP_NAMES.has(catRaw) ? catRaw : 'host'
  const periRaw = str(query.peri)
  const peri = cat === 'dev' && PERI_NAMES.has(periRaw) ? periRaw : ''

  let sub = str(query.sub)
  if (!subValid(tab, sub) || SUB_DEFAULTS.has(sub)) sub = ''

  const p = str(query.path)
  const path = tab === 'file' && p.startsWith('/') && p !== '/' ? p : ''

  const plugin = tab === 'plugins' && pluginValid(str(query.plugin)) ? str(query.plugin) : ''

  return { tab, cat, peri, sub, path, plugin }
}

// 由当前 query 与 patch 生成规范化 query；无关层级会被删除，默认值不写入。
export function deviceNavQuery(baseQuery = {}, patch = {}, opts = {}) {
  const isLocal = !!opts.isLocal
  const q = { ...baseQuery }
  for (const k of ['tab', 'cat', 'peri', 'sub', 'path', 'plugin']) delete q[k]

  let tab = patch.tab !== undefined ? patch.tab : str(baseQuery.tab)
  if (!TAB_NAMES.has(tab) || (isLocal && tab === 'lan')) tab = 'overview'
  if (tab !== 'overview') q.tab = tab

  if (tab === 'sysop') {
    let cat = patch.cat !== undefined ? patch.cat : str(baseQuery.cat)
    if (!SYSOP_NAMES.has(cat)) cat = 'host'
    q.cat = cat
    if (cat === 'dev') {
      const peri = patch.peri !== undefined ? patch.peri : str(baseQuery.peri)
      if (PERI_NAMES.has(peri)) q.peri = peri
    }
  }

  const sub = patch.sub !== undefined ? patch.sub : str(baseQuery.sub)
  if (subValid(tab, sub) && !SUB_DEFAULTS.has(sub)) q.sub = sub

  if (tab === 'file') {
    const p = patch.path !== undefined ? patch.path : str(baseQuery.path)
    if (typeof p === 'string' && p.startsWith('/') && p !== '/') q.path = p
  }
  if (tab === 'plugins') {
    const pl = patch.plugin !== undefined ? patch.plugin : str(baseQuery.plugin)
    if (pluginValid(pl)) q.plugin = pl
  }
  return q
}

// query 只用来比较导航层级，键顺序与类型不同也算不同
export function sameNavQuery(a = {}, b = {}) {
  const keys = ['tab', 'cat', 'peri', 'sub', 'path', 'plugin']
  return keys.every((k) => str(a[k]) === str(b[k]))
}

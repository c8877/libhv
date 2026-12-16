// 设备详情的页签与系统运维分组：页面与命令面板共用一份，
// 避免「加了页签但搜不到」这种两处维护的问题。
// keywords 只用于搜索匹配，界面上不显示。
export const DEVICE_TABS = [
  { name: 'overview', label: '概览', icon: 'Odometer', kw: 'overview 状态 总览 cpu 内存 负载' },
  { name: 'file', label: '文件', icon: 'FolderOpened', kw: 'file 文件 目录 上传 下载' },
  { name: 'caps', label: '能力', icon: 'Cpu', kw: 'caps 能力 权限 字典' },
  { name: 'plugins', label: '插件', icon: 'Box', kw: 'plugin 插件 扩展 安装 卸载 重载' },
]

// 页签的语义分组：11 个平铺很难扫，用分隔线切成「状态 / 数据 / 系统 / 外设 / 信息」
export const TAB_GROUPS = [
  { key: 'state', label: '状态', items: ['overview'] },
  { key: 'data', label: '数据', items: ['file'] },
  { key: 'system', label: '系统', items: ['plugins'] },
  { key: 'meta', label: '信息', items: ['caps'] },
]

// 系统运维已并入插件页：这里只剩「搜索词 → 插件」的索引，命令面板和旧深链共用。
// 老链接的 cat/peri 通过 LEGACY_CAT 映射到 plugin/group，不再有独立的运维页签。
export const SYSOP_ENTRIES = [
  { label: '设备与时钟', plugin: 'sysop-host', kw: 'device host 主机名 时间 时区 ntp rtc 电源 重启 关机' },
  { label: '诊断', plugin: 'sysop-proc', kw: 'diag sysdiag strace dmesg 日志 诊断 跟踪 进程' },
  { label: '资源限制', plugin: 'sysop-host', kw: 'limits ulimit rlimit 资源 限制 coredump' },
  { label: '防火墙', plugin: 'sysop-sec', kw: 'fw firewall iptables 防火墙' },
  { label: '网络配置', plugin: 'sysop-net', kw: 'net 网络 地址 路由 配置 ping dhcp' },
  { label: '账号', plugin: 'sysop-sec', kw: 'users 用户 账号 会话 锁定' },
  { label: '外设', plugin: 'sysop-dev', kw: 'peripheral 外设 串口 gpio usb 4g wifi 蓝牙 i2c spi' },
  { label: '局域网发现', plugin: 'lan-scan', kw: 'lan 局域网 扫描 发现 网段 接入 ssh 主机' },
  { label: 'nmap 扫描', plugin: 'lan-nmap', kw: 'nmap 端口 服务 版本 系统 脚本 漏洞 扫描' },
  { label: '网络连接', plugin: 'sysinfo-net', kw: 'net tcp udp unix ipc 连接 监听 套接字' },
  { label: '系统监控', plugin: 'sysinfo-metrics', kw: 'monitor metrics 监控 指标 曲线 采样 进程 cpu 内存 负载' },
]

// 旧 URL 的 cat → 插件：?tab=sysop&cat=host 这类链接不能再落到一个不存在的页签。
const LEGACY_CAT = {
  host: { plugin: 'sysop-host' },
  diag: { plugin: 'sysop-proc' },
  sysdiag: { plugin: 'sysop-proc' },
  limits: { plugin: 'sysop-host' },
  fw: { plugin: 'sysop-sec' },
  net: { plugin: 'sysop-net' },
  users: { plugin: 'sysop-sec' },
  dev: { plugin: 'sysop-dev', groupFromPeri: true },
}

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

// ---------------------------------------------------------------- 设备页 URL
// 设备页的所有层级都在 hash 的 query 里，前进/后退才能一层层退回去：
//   tab   主页签（概览省略）       plugin 插件页当前插件（仅 tab=plugins；默认插件不写）
//   group 插件内分组（仅 tab=plugins）  sub 子页（网络 scope / 监控视图）
//   path  文件管理器当前目录（仅 tab=file）
// 默认值不写进 URL；无关层级自动清掉，避免复制链接带上一堆状态。
// 旧的 tab=sysop&cat=..&peri=.. 链接在读入时改写成插件页，不保留第二套层级。
const TAB_NAMES = new Set(DEVICE_TABS.map((t) => t.name))
const PERI_NAMES = new Set(PERIPHERAL_GROUPS.map((g) => g.name))
const SUB_DEFAULTS = new Set([])
// 插件 id 由插件自己声明，这里只做字符集校验，不校验是否存在
const PLUGIN_ID_RE = /^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$/
const pluginValid = (v) => typeof v === 'string' && PLUGIN_ID_RE.test(v)

function str(v) {
  return typeof v === 'string' ? v : ''
}

function subValid(tab, sub) {
  return false
}

// 旧系统运维深链 → 插件页：cat 决定插件，外设的 peri 决定插件内的分组。
function legacySysop(query) {
  const m = LEGACY_CAT[str(query.cat)] || LEGACY_CAT.host
  const peri = str(query.peri)
  return {
    plugin: m.plugin,
    group: m.groupFromPeri && PERI_NAMES.has(peri) ? peri : '',
  }
}

// 旧局域网深链 → 两个插件：接入/快扫是 lan-scan，七个 nmap 场景是 lan-nmap 的对应分组
function legacyLan(sub) {
  if (!sub || sub === 'access') return { plugin: 'lan-scan', group: '' }
  return { plugin: 'lan-nmap', group: sub }
}

export function readDeviceNav(query = {}, opts = {}) {
  const isLocal = !!opts.isLocal
  const rawTab = str(query.tab)
  let tab = rawTab
  if (tab === 'sysop') tab = 'plugins'
  if (tab === 'lan') tab = 'plugins'
  if (tab === 'net') tab = 'plugins'
  if (tab === 'monitor') tab = 'plugins'
  if (!TAB_NAMES.has(tab)) tab = 'overview'

  let sub = str(query.sub)
  if (!subValid(tab, sub) || SUB_DEFAULTS.has(sub)) sub = ''

  const p = str(query.path)
  const path = tab === 'file' && p.startsWith('/') && p !== '/' ? p : ''

  let plugin = tab === 'plugins' && pluginValid(str(query.plugin)) ? str(query.plugin) : ''
  let group = tab === 'plugins' && str(query.group) ? str(query.group) : ''
  if (tab === 'plugins' && str(query.tab) === 'sysop') {
    const legacy = legacySysop(query)
    plugin = legacy.plugin
    group = legacy.group
  }
  if (tab === 'plugins' && str(query.tab) === 'lan') {
    const legacy = legacyLan(str(query.sub))
    plugin = legacy.plugin
    group = legacy.group
  }
  // 旧「网络」页签（网卡/TCP/UDP/UNIX/IPC）→ 快照插件的连接表
  if (tab === 'plugins' && rawTab === 'net' && !plugin) plugin = 'sysinfo-net'
  // 旧「监控」页签 → 系统监控插件；旧 sub=metric 落到采样配置分组
  if (tab === 'plugins' && rawTab === 'monitor') {
    plugin = 'sysinfo-metrics'
    group = str(query.sub) === 'metric' ? 'config' : ''
  }
  // 插件 id 还没解析出来时，分组没有归属，丢掉
  if (!plugin) group = ''

  return { tab, group, sub, path, plugin }
}

// 由当前 query 与 patch 生成规范化 query；无关层级会被删除，默认值不写入。
export function deviceNavQuery(baseQuery = {}, patch = {}, opts = {}) {
  const isLocal = !!opts.isLocal
  const q = { ...baseQuery }
  for (const k of ['tab', 'cat', 'peri', 'sub', 'path', 'plugin']) delete q[k]

  let tab = patch.tab !== undefined ? patch.tab : str(baseQuery.tab)
  if (tab === 'sysop') tab = 'plugins'
  if (tab === 'lan') tab = 'plugins'
  if (tab === 'net') tab = 'plugins'
  if (tab === 'monitor') tab = 'plugins'
  if (!TAB_NAMES.has(tab)) tab = 'overview'
  if (tab !== 'overview') q.tab = tab

  const sub = patch.sub !== undefined ? patch.sub : str(baseQuery.sub)
  if (subValid(tab, sub) && !SUB_DEFAULTS.has(sub)) q.sub = sub

  if (tab === 'file') {
    const p = patch.path !== undefined ? patch.path : str(baseQuery.path)
    if (typeof p === 'string' && p.startsWith('/') && p !== '/') q.path = p
  }
  if (tab === 'plugins') {
    let pl = patch.plugin !== undefined ? patch.plugin : str(baseQuery.plugin)
    let g = patch.group !== undefined ? patch.group : str(baseQuery.group)
    if (str(patch.tab) === 'sysop' || str(baseQuery.tab) === 'sysop') {
      const legacy = legacySysop({ cat: patch.cat !== undefined ? patch.cat : baseQuery.cat, peri: patch.peri !== undefined ? patch.peri : baseQuery.peri })
      pl = legacy.plugin
      g = legacy.group
    }
    if (str(patch.tab) === 'lan' || str(baseQuery.tab) === 'lan') {
      const legacy = legacyLan(patch.sub !== undefined ? str(patch.sub) : str(baseQuery.sub))
      pl = legacy.plugin
      g = legacy.group
    }
    // 旧「网络」页签（?tab=net&sub=tcp）→ 快照插件的连接表
    if ((str(patch.tab) === 'net' || str(baseQuery.tab) === 'net') && !pl) pl = 'sysinfo-net'
    // 旧「监控」页签 → 系统监控插件；旧 sub=metric 落到采样配置分组
    if ((str(patch.tab) === 'monitor' || str(baseQuery.tab) === 'monitor') && !pl) {
      pl = 'sysinfo-metrics'
      const legacySub = patch.sub !== undefined ? str(patch.sub) : str(baseQuery.sub)
      if (!g && legacySub === 'metric') g = 'config'
    }
    if (pluginValid(pl)) q.plugin = pl
    if (pl && g) q.group = g
  }
  return q
}

// query 只用来比较导航层级，键顺序与类型不同也算不同
export function sameNavQuery(a = {}, b = {}) {
  const keys = ['tab', 'group', 'sub', 'path', 'plugin']
  return keys.every((k) => str(a[k]) === str(b[k]))
}

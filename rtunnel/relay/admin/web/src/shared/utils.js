import { ElMessage } from 'element-plus'

export function bytes(n, iec = false) {
  n = Number(n) || 0
  const units = iec
    ? ['B', 'KiB', 'MiB', 'GiB', 'TiB', 'PiB']
    : ['B', 'KB', 'MB', 'GB', 'TB', 'PB']
  let i = 0
  while (n >= 1024 && i < units.length - 1) {
    n /= 1024
    i++
  }
  const digits = i === 0 ? 0 : n >= 100 ? 0 : n >= 10 ? 1 : 2
  return n.toFixed(digits) + ' ' + units[i]
}

// 1024 进制、最多 1 位小数；用量/费用/租户页共用这套口径
export function bytesIec(n) {
  const units = ['B', 'KiB', 'MiB', 'GiB', 'TiB']
  let v = Number(n) || 0
  let i = 0
  while (v >= 1024 && i < units.length - 1) { v /= 1024; i++ }
  return (i === 0 ? String(v) : v.toFixed(v >= 100 ? 0 : 1)) + ' ' + units[i]
}

// 秒数 → "1天2小时" / "3分4秒"，用量与费用页共用
export function spanText(seconds) {
  let s = Math.round(Number(seconds) || 0)
  const d = Math.floor(s / 86400); s -= d * 86400
  const h = Math.floor(s / 3600); s -= h * 3600
  const m = Math.floor(s / 60); s -= m * 60
  if (d) return `${d}天${h}小时`
  if (h) return `${h}小时${m}分`
  if (m) return `${m}分${s}秒`
  return `${s}秒`
}

export function duration(ms) {
  let s = Math.max(0, Math.floor((Number(ms) || 0) / 1000))
  const d = Math.floor(s / 86400)
  s %= 86400
  const h = Math.floor(s / 3600)
  s %= 3600
  const m = Math.floor(s / 60)
  s %= 60
  if (d) return d + '天 ' + h + '小时'
  if (h) return h + '小时 ' + m + '分'
  if (m) return m + '分 ' + s + '秒'
  return s + '秒'
}

export function ago(ms) {
  const t = Number(ms) || 0
  if (!t) return '—'
  const diff = Math.max(0, Date.now() - t)
  if (diff < 1000) return '刚刚'
  if (diff < 60000) return Math.floor(diff / 1000) + ' 秒'
  if (diff < 3600000) return Math.floor(diff / 60000) + ' 分钟'
  if (diff < 86400000) return Math.floor(diff / 3600000) + ' 小时'
  return Math.floor(diff / 86400000) + ' 天'
}

// 「多久以前」的人类可读文案：设备列表/详情与 client 控制台共用。
// never 是「从未发生」时的占位（设备从没上线过用「从未上线」，其它地方用 —）。
export function agoText(ms, never = '—') {
  const s = ago(ms)
  if (s === '—') return never
  return s === '刚刚' ? s : s + '前'
}

export function time(ms) {
  const t = Number(ms) || 0
  if (!t) return '—'
  const d = new Date(t)
  const p = (n) => String(n).padStart(2, '0')
  return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate()) +
    ' ' + p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds())
}

// 到分钟的时间（列表/版本行用，不显示秒）
export function timeShort(ms) {
  const t = Number(ms) || 0
  if (!t) return '—'
  const d = new Date(t)
  const p = (n) => String(n).padStart(2, '0')
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`
}

// 进程/内存的 KB 值：小于 1M 用 K，避免进程列表里出现 "0.0M"
export function kbText(kb) {
  const n = Number(kb) || 0
  if (n >= 1048576) return (n / 1048576).toFixed(1) + 'G'
  if (n >= 1024) return (n / 1024).toFixed(1) + 'M'
  return n + 'K'
}

// 颜色从 CSS 变量取：深色/主题切换时和页面一起变（变量由 style.css 定义）
export function cssColor(name, fallback) {
  const v = getComputedStyle(document.documentElement).getPropertyValue(name).trim()
  return v || fallback
}

// 网卡有 IFF_UP（管理态）和 operstate（链路态）两层状态，展示以链路态为准
export function nicLinkUp(nic) {
  if (!nic) return false
  if (nic.operstate) return nic.operstate === 'up'
  return !!nic.up
}

// 磁盘用量：按总量选择 K/M/G，返回 {used,total,unit}
export function kbPair(usedKb, totalKb) {
  const k = Number(totalKb) || 0
  let unit = 'K'
  let div = 1
  if (k >= 100 * 1024) {
    unit = 'G'
    div = 1024 * 1024
  } else if (k >= 1024) {
    unit = 'M'
    div = 1024
  }
  const f = (v) => {
    const n = (Number(v) || 0) / div
    return Math.abs(n) >= 10 ? n.toFixed(1) : n.toFixed(2)
  }
  return { used: f(usedKb), total: f(totalKb), unit }
}

export function downloadBlob(blob, name) {
  const url = URL.createObjectURL(blob)
  const a = document.createElement('a')  // ui-allow: 浏览器下载要临时 <a>，Element 没有对应组件
  a.href = url
  a.download = name
  a.click()
  URL.revokeObjectURL(url)
}

export function downloadJson(name, data) {
  downloadBlob(new Blob([JSON.stringify(data, null, 2)], { type: 'application/json' }), name)
}

export async function copyText(text, okMsg = '已复制') {
  try {
    await navigator.clipboard.writeText(text)
    ElMessage.success(okMsg)
  } catch (e) {
    ElMessage.warning('复制失败，请手动选择')
  }
}

// 插件版本比较：各段按数字比，缺失段当 0（1.2.10 > 1.2.9）
export function cmpVersion(a, b) {
  const pa = String(a || '').split(/[^0-9]+/).filter(Boolean).map(Number)
  const pb = String(b || '').split(/[^0-9]+/).filter(Boolean).map(Number)
  const n = Math.max(pa.length, pb.length)
  for (let i = 0; i < n; i++) {
    const d = (pa[i] || 0) - (pb[i] || 0)
    if (d) return d
  }
  return 0
}

// 表格/详情里空值统一显示为 '-'（undefined/null/空串）
export function text(v) {
  return v === undefined || v === null || v === '' ? '-' : String(v)
}

// 运行时长：天/小时/分/秒，按最大非零单位取两段
export function fmtUptime(s) {
  s = Math.max(0, Number(s) || 0)
  const d = Math.floor(s / 86400)
  const h = Math.floor((s % 86400) / 3600)
  const m = Math.floor((s % 3600) / 60)
  if (d) return d + ' 天 ' + h + ' 小时'
  if (h) return h + ' 小时 ' + m + ' 分'
  return m + ' 分 ' + Math.floor(s % 60) + ' 秒'
}

// HEX 视图：每行 16 字节，8 字节后空一格，右侧跟可打印字符；
// baseOffset 是这一段的文件偏移（分页查看用），行首显示 8 位十六进制地址。
export function hexDump(bytes, baseOffset = 0) {
  const a = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes)
  const lines = []
  for (let i = 0; i < a.length; i += 16) {
    const n = Math.min(16, a.length - i)
    let hex = ''
    let asc = ''
    for (let j = 0; j < 16; j++) {
      if (j < n) {
        const b = a[i + j]
        hex += b.toString(16).padStart(2, '0').toUpperCase() + ' '
        asc += b >= 32 && b < 127 ? String.fromCharCode(b) : '.'
      } else {
        hex += '   '
      }
      if (j === 7) hex += ' '
    }
    lines.push((baseOffset + i).toString(16).padStart(8, '0').toUpperCase() + '  ' + hex + ' |' + asc + '|')
  }
  return lines.join('\n')
}

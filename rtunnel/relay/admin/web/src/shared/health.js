// 概览页「需要注意」的判定：只吃已加载的快照，不额外发请求。
// 抽成纯函数是为了能单测阈值，也避免 DeviceView 再长一截。
// 返回的 action 是页签名，由页面映射成 switchMainTab。
export const NOTE_LIMIT = 3
export const DISK_WARN = 80
export const DISK_BAD = 90
export const MEM_WARN = 90
export const LOAD_PER_CORE = 2
export const TEMP_WARN = 75
export const FLASH_WARN = 90

export function deviceNotes({ disks, memPct, memText, cpuCount, load1, tempC, tempText, certValid, diskHealth }) {
  const out = []

  // 用 pct 判定：disks 里的 total/used 是给人看的字符串（带单位），不是数字
  const worst = (disks || [])
    .filter((d) => d && Number(d.pct) > 0)
    .sort((a, b) => b.pct - a.pct)[0]
  if (worst && worst.pct >= DISK_WARN) {
    out.push({
      key: 'disk',
      tone: worst.pct >= DISK_BAD ? 'danger' : 'warn',
      title: '磁盘空间' + (worst.pct >= DISK_BAD ? '告急' : '偏紧'),
      detail: `${worst.mount} 已用 ${worst.pct}%（${worst.used} / ${worst.total} ${worst.unit}）`,
      action: 'storage',
    })
  }

  if (Number(memPct) >= MEM_WARN) {
    out.push({
      key: 'mem',
      tone: 'warn',
      title: '内存占用偏高',
      detail: `${memPct}%${memText ? '（' + memText + '）' : ''}`,
      action: 'proc',
    })
  }

  const cores = Number(cpuCount) || 0
  const load = Number(load1) || 0
  if (cores > 0 && load / cores >= LOAD_PER_CORE) {
    out.push({
      key: 'load',
      tone: 'warn',
      title: '负载偏高',
      detail: `1 分钟负载 ${load.toFixed(2)}，${cores} 核平均 ${(load / cores).toFixed(2)}`,
      action: 'proc',
    })
  }

  if (tempC != null && Number(tempC) >= TEMP_WARN) {
    out.push({
      key: 'temp',
      tone: 'danger',
      title: '温度偏高',
      detail: (tempText || tempC.toFixed(1) + ' °C') + '，检查散热或降频',
      action: 'monitor',
    })
  }

  // 只认明确的 false：老 agent 不上报这个字段时不要误报
  if (certValid === false) {
    out.push({
      key: 'cert',
      tone: 'danger',
      title: '证书已过期',
      detail: 'mTLS 握手会失败，需要重新签发',
      action: 'caps',
    })
  }

  const h = diskHealth || null
  const life = h ? (h.life_mlc != null ? h.life_mlc : h.life_slc) : null
  if (life != null && life >= FLASH_WARN) {
    out.push({
      key: 'flash',
      tone: 'warn',
      title: '闪存寿命接近上限',
      detail: `${h.device || '闪存'} 寿命已用 ${life}%`,
      action: 'caps',
    })
  }

  // 概览不是告警页：按严重程度排序，最多三条，多了反而没人看
  const rank = { danger: 0, warn: 1 }
  return out.sort((a, b) => rank[a.tone] - rank[b.tone]).slice(0, NOTE_LIMIT)
}

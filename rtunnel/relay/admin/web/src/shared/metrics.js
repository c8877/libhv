import { reactive } from 'vue'
import { Api } from '@/shared/api.js'

// 采样点缓存：`<devid>|<series>` -> [{ ts, v, rx, tx }]
//
// 监控采样已迁到设备插件 sysinfo-metrics：这里不再走监控专用 REST 接口，
// 统一用插件调用 `series_points` 取点位。监控页按设备的采样配置拉取，
// 概览的迷你曲线和「最近值」读同一份缓存，不各自请求一遍；换设备只是换 key，
// 不会把上一台的曲线带过去。
const cache = reactive({})
const lastTs = reactive({})
const inflight = {}

const SERIES_PLUGIN = 'sysinfo-metrics'

function key(devid, name) {
  return (devid || '') + '|' + name
}

export function seriesPoints(devid, name) {
  return cache[key(devid, name)] || []
}

export function lastValue(devid, name) {
  const pts = seriesPoints(devid, name)
  if (!pts.length) return null
  const p = pts[pts.length - 1]
  const v = Number(p && p.v)
  return Number.isFinite(v) ? v : null
}

// 概览迷你曲线：最多取最近 120 点，映射到 600x110 的 viewBox
export function sparkPath(devid, name) {
  const pts = seriesPoints(devid, name)
  if (!pts.length) return ''
  if (pts.length === 1) {
    const y = (110 - Math.max(0, Math.min(100, Number(pts[0].v) || 0))).toFixed(1)
    return '0,' + y + ' 600,' + y
  }
  const arr = pts.slice(-120)
  const t0 = Number(arr[0].ts) || 0
  const t1 = Number(arr[arr.length - 1].ts) || 0
  const span = Math.max(1, t1 - t0)
  const out = []
  for (const p of arr) {
    const x = ((Number(p.ts) - t0) / span) * 600
    const v = Math.max(0, Math.min(100, Number(p.v) || 0))
    out.push(x.toFixed(1) + ',' + (110 - v).toFixed(1))
  }
  return out.join(' ')
}

export function dropSeries(devid, name) {
  const k = key(devid, name)
  delete cache[k]
  delete lastTs[k]
}

// 把插件最新点追加到缓存；相同或更旧的时间戳不重复写入。
export function pushSeriesPoint(devid, name, point) {
  if (!name || !point || typeof point !== 'object') return false
  const ts = Number(point.ts) || 0
  if (!ts) return false
  const k = key(devid, name)
  const arr = cache[k] || []
  if (arr.length && (Number(arr[arr.length - 1].ts) || 0) >= ts) return false
  if (!cache[k]) cache[k] = []
  cache[k].push(point)
  while (cache[k].length > 300) cache[k].shift()
  lastTs[k] = Math.max(lastTs[k] || 0, ts)
  return true
}

function pluginCall(devid, op, params) {
  return Api.post('/api/v1/agents/' + encodeURIComponent(devid) + '/plugin', {
    op: 'plugin_call',
    params: { id: SERIES_PLUGIN, op, params: params || {} },
  })
}

// 批量拉取若干序列的增量点。逐条请求（与旧接口一致）：单条序列最多几百点，
// 避免设备本地页 30KB 响应上限在同时选多个指标时被顶爆；同一条序列同时只会
// 有一个请求，切页签/图表刷新重叠时复用同一个 promise。
export async function pullSeriesPoints(devid, names, full) {
  const want = [...new Set((names || []).filter(Boolean))]
  const pullOne = async (name) => {
    const k = key(devid, name)
    if (inflight[k]) return inflight[k]
    const since = full ? 0 : (lastTs[k] || 0)
    let p
    p = (async () => {
      try {
        const r = await pluginCall(devid, 'series_points', {
          series: name,
          since_ts: since,
          max_points: 300,
        })
        const item = r && r.ok === true && r.data && r.data.items && r.data.items[name]
        if (!item || !Array.isArray(item.points)) return
        if (item.truncated && since > 0) {
          // 环形缓冲已经绕圈，说明中间有点丢了，整段重拉
          lastTs[k] = 0
          delete inflight[k]
          await pullSeriesPoints(devid, [name], true)
          return
        }
        if (!since) cache[k] = []
        cache[k] = (cache[k] || []).concat(item.points)
        while (cache[k].length > 300) cache[k].shift()
        lastTs[k] = Number(item.newest_ts) || since
      } catch (e) {
        /* 离线或该指标暂时没有数据 */
      }
    })()
    inflight[k] = p
    try { await p } finally { if (inflight[k] === p) delete inflight[k] }
  }
  await Promise.all(want.map(pullOne))
}

// 单条序列的增量点（沿旧接口签名，内部走批量实现）。
export function pullSeriesPoint(agentBase, devid, name, full) {
  return pullSeriesPoints(devid, [name], full)
}

// 概览只关心 cpu / mem 的最近值与迷你曲线，与采样配置无关。
// 节流 3 秒：loadAll 的定时刷新和这里可能叠在同一次点击上。
let quickAt = 0
export async function pullOverviewSeries(agentBase, devid, force) {
  const now = Date.now()
  if (!force && now - quickAt < 3000) return
  quickAt = now
  await pullSeriesPoints(devid, ['cpu', 'mem'], false)
}

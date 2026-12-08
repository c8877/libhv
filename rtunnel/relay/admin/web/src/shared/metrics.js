import { reactive } from 'vue'
import { Api } from '@/shared/api.js'

// 采样点缓存：`<devid>|<series>` -> [{ ts, v, rx, tx }]
//
// 监控页按设备的采样配置拉取，概览的迷你曲线和「最近值」读同一份缓存，
// 不各自请求一遍；换设备只是换 key，不会把上一台的曲线带过去。
const cache = reactive({})
const lastTs = reactive({})
const inflight = {}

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

export function dropDevice(devid) {
  const prefix = (devid || '') + '|'
  for (const k of Object.keys(cache)) {
    if (k.startsWith(prefix)) {
      delete cache[k]
      delete lastTs[k]
    }
  }
}

// 拉一条序列的增量点。同一条序列同时只会有一个请求，切页签/轮询重叠时复用。
export async function pullSeriesPoint(agentBase, devid, name, full) {
  const k = key(devid, name)
  if (inflight[k]) return inflight[k]
  const since = full ? 0 : (lastTs[k] || 0)
  inflight[k] = Api.get(agentBase + '/metrics/series?series=' + encodeURIComponent(name) +
    '&since_ts=' + since)
    .then((r) => {
      // 环形缓冲已经绕圈了，说明中间有点丢了，整段重拉
      if (r && r.truncated && since) {
        lastTs[k] = 0
        delete inflight[k]
        return pullSeriesPoint(agentBase, devid, name, true)
      }
      if (!since) cache[k] = []
      cache[k] = (cache[k] || []).concat((r && r.points) || [])
      while (cache[k].length > 300) cache[k].shift()
      lastTs[k] = (r && r.newest_ts) || since
    })
    .catch(() => { /* 离线或该指标暂时没有数据 */ })
    .finally(() => { delete inflight[k] })
  return inflight[k]
}

// 概览只关心 cpu / mem 的最近值与迷你曲线，与采样配置无关。
// 节流 3 秒：loadAll 的定时刷新和这里可能叠在同一次点击上。
let quickAt = 0
export async function pullOverviewSeries(agentBase, devid, force) {
  const now = Date.now()
  if (!force && now - quickAt < 3000) return
  quickAt = now
  await Promise.all(['cpu', 'mem'].map((n) => pullSeriesPoint(agentBase, devid, n, false)))
}

// 图表数据组装：把共享采样点整理成 chart.js 的 labels + datasets，以及统一的折线图选项。
// PluginCards（插件 chart 卡片）与单测共用；纯函数，不碰 DOM 和 chart.js。
export function rateArrays(pts) {
  let prx = 0
  let ptx = 0
  let prev = 0
  const rx = []
  const tx = []
  for (const p of pts || []) {
    const t = Number(p.ts) || 0
    const dt = prev ? Math.max(1, t - prev) / 1000 : 1
    rx.push([t, prev ? Math.max(0, (Number(p.rx) - prx) / dt) : 0])
    tx.push([t, prev ? Math.max(0, (Number(p.tx) - ptx) / dt) : 0])
    prx = Number(p.rx) || 0
    ptx = Number(p.tx) || 0
    prev = t
  }
  return { rx, tx }
}

export function buildChartData({ groupKey, names, pointsOf, labelOf, colors }) {
  const tsSet = new Set()
  const raw = {}
  for (const name of names || []) {
    const pts = pointsOf(name) || []
    if (groupKey === 'rate') {
      const v = rateArrays(pts)
      raw[name] = v
      v.rx.forEach((x) => tsSet.add(x[0]))
      v.tx.forEach((x) => tsSet.add(x[0]))
    } else {
      const arr = pts.map((p) => [Number(p.ts), Number(p.v) || 0])
      raw[name] = arr
      arr.forEach((x) => tsSet.add(x[0]))
    }
  }
  const timestamps = [...tsSet].sort((a, b) => a - b)
  if (!timestamps.length) return null
  const idx = new Map(timestamps.map((t, i) => [t, i]))
  const put = (arr) => {
    const out = new Array(timestamps.length).fill(null)
    arr.forEach((x) => {
      const i = idx.get(x[0])
      if (i !== undefined) out[i] = x[1]
    })
    return out
  }
  const palette = colors && colors.length ? colors : ['#4a9eff']
  const datasets = []
  ;(names || []).forEach((name, si) => {
    const color = palette[si % palette.length]
    const v = raw[name]
    if (groupKey === 'rate') {
      datasets.push({
        label: labelOf(name) + ' RX', data: put(v.rx), borderColor: color,
        borderWidth: 2, pointRadius: 0,
      })
      datasets.push({
        label: labelOf(name) + ' TX', data: put(v.tx), borderColor: color,
        borderDash: [4, 3], borderWidth: 2, pointRadius: 0,
      })
    } else {
      datasets.push({
        label: labelOf(name), data: put(v), borderColor: color,
        backgroundColor: color + '1f', borderWidth: 2, pointRadius: 0,
        fill: true, tension: 0.2,
      })
    }
  })
  return { timestamps, datasets }
}

export function formatChartLabels(timestamps) {
  return (timestamps || []).map((t) =>
    new Date(t).toLocaleTimeString('zh-CN', { hour12: false }))
}

export function lineChartOptions() {
  return {
    animation: false,
    responsive: true,
    maintainAspectRatio: false,
    interaction: { mode: 'index', intersect: false },
    plugins: { legend: { display: true, labels: { boxWidth: 10 } } },
    scales: { x: { display: false }, y: { beginAtZero: true, ticks: { maxTicksLimit: 4 } } },
  }
}

// 图表数据组装单测：rate 计算、时序对齐、labels/datasets 与统一选项。
import {
  rateArrays, buildChartData, formatChartLabels, lineChartOptions,
} from '../src/shared/chart-data.js'

let bad = 0
function ok(name, cond, detail) {
  if (cond) console.log('  ok  ' + name)
  else { bad++; console.error('  FAIL ' + name + ' - ' + JSON.stringify(detail)) }
}

const rates = rateArrays([
  { ts: 1000, rx: 100, tx: 50 },
  { ts: 3000, rx: 500, tx: 250 },
])
ok('首个采样点速率为 0', rates.rx[0][1] === 0 && rates.tx[0][1] === 0, rates)
ok('速率按 dt 折算', rates.rx[1][1] === 200 && rates.tx[1][1] === 100, rates)

const colors = ['#4a9eff', '#f5a623']
const built = buildChartData({
  groupKey: 'cpu',
  names: ['cpu', 'mem'],
  pointsOf: (name) => (name === 'cpu'
    ? [{ ts: 1000, v: 10 }, { ts: 2000, v: 20 }]
    : [{ ts: 2000, v: 40 }, { ts: 3000, v: 50 }]),
  labelOf: (name) => name.toUpperCase(),
  colors,
})
ok('时间轴取并集并升序', JSON.stringify(built.timestamps) === JSON.stringify([1000, 2000, 3000]),
  built.timestamps)
ok('不同序列按时间对齐补 null',
  JSON.stringify(built.datasets[0].data) === JSON.stringify([10, 20, null]) &&
  JSON.stringify(built.datasets[1].data) === JSON.stringify([null, 40, 50]), built.datasets)
ok('非速率序列带填充与颜色', built.datasets[0].fill === true &&
  built.datasets[0].borderColor === '#4a9eff' && built.datasets[0].backgroundColor === '#4a9eff1f',
  built.datasets[0])
ok('空序列返回 null', buildChartData({
  groupKey: 'cpu', names: ['cpu'], pointsOf: () => [], labelOf: (x) => x, colors,
}) === null)

const rateBuilt = buildChartData({
  groupKey: 'rate',
  names: ['eth0'],
  pointsOf: () => [{ ts: 1000, rx: 0, tx: 0 }, { ts: 2000, rx: 2000, tx: 1000 }],
  labelOf: (name) => name,
  colors,
})
ok('速率图拆成 RX/TX 两条线', rateBuilt.datasets.length === 2 &&
  rateBuilt.datasets[0].label === 'eth0 RX' && rateBuilt.datasets[1].label === 'eth0 TX' &&
  rateBuilt.datasets[1].borderDash.length === 2, rateBuilt.datasets)

const labels = formatChartLabels([0])
ok('labels 格式化为本地时间', labels.length === 1 && /^\d{2}:\d{2}:\d{2}$/.test(labels[0]), labels)

const opt = lineChartOptions()
ok('统一的折线图选项', opt.animation === false && opt.responsive === true &&
  opt.maintainAspectRatio === false && opt.scales.x.display === false &&
  opt.scales.y.beginAtZero === true, opt)

if (bad) {
  console.error(`[chart-data] ${bad} 条用例失败`)
  process.exit(1)
}
console.log('[chart-data] OK')

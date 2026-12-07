// 概览「需要注意」的阈值单测。判定是纯函数，改阈值不会影响别处，
// 但误报/漏报都直接影响「要不要动手」，所以钉住几个边界。
import { deviceNotes } from '../src/shared/health.js'

const disk = (pct) => ({ mount: '/', pct, used: '8G', total: '10G', unit: 'G' })
const cases = [
  ['空数据不报警', {}, 0],
  ['磁盘 90 报 danger', { disks: [disk(93)] }, 1],
  ['磁盘 85 报 warn', { disks: [disk(85)] }, 1],
  ['磁盘 79 不报', { disks: [disk(79)] }, 0],
  ['多个挂载点只看最满的', { disks: [disk(20), disk(95), disk(50)] }, 1],
  ['内存 95 报', { memPct: 95, memText: '3.8 / 4 GB' }, 1],
  ['内存 89 不报', { memPct: 89 }, 0],
  ['负载按核数折算', { cpuCount: 4, load1: 9 }, 1],
  ['负载未超每核 2 不报', { cpuCount: 4, load1: 7.9 }, 0],
  ['没有核数不判断负载', { cpuCount: 0, load1: 99 }, 0],
  ['温度 76 报', { tempC: 76 }, 1],
  ['证书 false 报', { certValid: false }, 1],
  ['证书未上报不误报', { certValid: null }, 0],
  ['闪存 90 报', { diskHealth: { device: 'mmcblk0', life_mlc: 92 } }, 1],
  ['闪存 89 不报', { diskHealth: { device: 'mmcblk0', life_mlc: 89 } }, 0],
  ['最多三条', { memPct: 95, cpuCount: 2, load1: 10, tempC: 90, certValid: false }, 3],
]

let bad = 0
for (const [name, input, want] of cases) {
  const got = deviceNotes(input)
  if (got.length !== want) {
    bad++
    console.error(`[health] FAIL ${name}: 期望 ${want} 条，实际 ${got.length} ${JSON.stringify(got.map((n) => n.key))}`)
  }
}

const order = deviceNotes({ disks: [disk(85)], tempC: 90, memPct: 95 })
if (order[0].tone !== 'danger') {
  bad++
  console.error('[health] FAIL 严重项应排在前面：' + order.map((n) => n.tone).join(','))
}

if (bad) process.exit(1)
console.log(`[health] OK: ${cases.length} 条阈值用例通过`)

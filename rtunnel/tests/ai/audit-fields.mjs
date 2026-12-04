// 字段覆盖审计：按每张表的第一个示例句子调一次，看方案数、评分排序与字段覆盖。
// 「未填」允许出现（写进 missing 就是交代过了）；只有「既没值、也不在 missing 里」才算漏字段。
// 用法：RT=https://host:9443 ATK=... node rtunnel/tests/ai/audit-fields.mjs
const RT = (process.env.RT || '').replace(/\/$/, '')
const ATK = process.env.ATK || ''

// 少量表单必须靠页面上下文才有正确答案；给一份最小样例，别把「没有上下文」当成模型漏填
const CTX = {
  'sysop.diag.diag_cmd': {
    commands: [
      { id: 'ping', label: '连通性', group: '网络' },
      { id: 'dns', label: 'DNS 解析', group: '网络' },
      { id: 'tcp', label: '端口探测', group: '网络' },
      { id: 'ifstat', label: '接口统计', group: '网络' },
    ],
  },
  'sysop.diag.strace': { processes: [{ pid: 1234, name: 'rtunnel-agent' }] },
  'sysop.network.route_add': {
    interfaces: [
      { ifname: 'eth0', addresses: ['192.168.123.123/24'], gateway: '' },
      { ifname: 'eth1', addresses: ['192.168.1.135/24'], gateway: '192.168.1.1' },
    ],
    default_routes: [{ gateway: '192.168.1.1', dev: 'eth1' }],
  },
  'deploy.agent.options': {
    component: 'agent', default_prefix: '/opt/rtunnel/agent',
    probe: { systemd: true, arch: 'x86_64', os: 'linux' },
  },
}

const ONLY = (process.env.ONLY || '').split(',').map((x) => x.trim()).filter(Boolean)
const forms = await (await fetch(RT + '/api/v1/ai/forms', { headers: { Authorization: 'Bearer ' + ATK } })).json()
let bad = 0
for (const f of forms.rows) {
  if (f.form_key === 'device.nmap.scan') continue   // 字段按场景动态给，单独测
  if (ONLY.length && !ONLY.includes(f.form_key)) continue
  const body = {
    form_key: f.form_key,
    intent: (f.chips || [])[0] || '',
    values: {},
    context: CTX[f.form_key] || {},
  }
  let d = null
  let err = ''
  try {
    const r = await fetch(RT + '/api/v1/ai/assist', {
      method: 'POST',
      headers: { Authorization: 'Bearer ' + ATK, 'Content-Type': 'application/json', 'X-AI-Eval': '1' },
      body: JSON.stringify(body),
    })
    const j = await r.json()
    if (!r.ok) err = j.error || ('HTTP ' + r.status)
    else d = j.data
  } catch (e) { err = e.message }
  const keys = (f.fields || []).map((x) => x.key)
  const opts = (d && d.options) || []
  const top = opts[0] || {}
  const got = Object.keys(top.fields || {})
  const listed = new Set(top.missing || [])
  const unfilled = keys.filter((k) => !got.includes(k))
  const lost = unfilled.filter((k) => !listed.has(k))
  const scores = opts.map((o) => o.score)
  const sorted = scores.every((s, i) => i === 0 || scores[i - 1] >= s)
  const flags = []
  if (opts.length < 3) flags.push(`方案只有 ${opts.length} 个`)
  if (!sorted) flags.push('评分没按从高到低排')
  if (lost.length) flags.push('漏字段（没值也没说明）: ' + lost.join(','))
  if (flags.length) bad++
  console.log(`${f.form_key.padEnd(30)} 方案=${String(opts.length).padStart(2)} `
    + `覆盖=${got.length}/${keys.length} 评分=${scores.slice(0, 4).join(',')}`
    + (unfilled.length ? ` 未填=${unfilled.join(',')}` : '')
    + (flags.length ? '  ⚠ ' + flags.join('；') : '') + (err ? '  错误: ' + err.slice(0, 50) : ''))
}
console.log(bad ? `\n${bad} 张表需要检查` : '\n全部表单方案数与字段覆盖正常')
if (bad) process.exit(1)

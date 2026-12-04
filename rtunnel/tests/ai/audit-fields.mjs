// 字段覆盖审计：按每张表的第一个示例句子调一次，看方案数、评分排序与字段覆盖。
// 用法：RT=https://host:9443 ATK=... node rtunnel/tests/ai/audit-fields.mjs
const RT = (process.env.RT || '').replace(/\/$/, '')
const ATK = process.env.ATK || ''
const forms = await (await fetch(RT + '/api/v1/ai/forms', { headers: { Authorization: 'Bearer ' + ATK } })).json()
let bad = 0
for (const f of forms.rows) {
  if (f.form_key === 'device.nmap.scan') continue   // 字段按场景动态给，单独测
  const body = { form_key: f.form_key, intent: (f.chips || [])[0] || '', values: {}, context: {} }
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
  const miss = keys.filter((k) => !got.includes(k))
  const scores = opts.map((o) => o.score)
  const sorted = scores.every((s, i) => i === 0 || scores[i - 1] >= s)
  const flags = []
  if (opts.length < 6) flags.push(`方案只有 ${opts.length} 个`)
  if (!sorted) flags.push('评分没按从高到低排')
  if (miss.length) flags.push('顶层方案缺 ' + miss.join(','))
  if (flags.length) bad++
  console.log(`${f.form_key.padEnd(30)} 方案=${String(opts.length).padStart(2)} `
    + `覆盖=${got.length}/${keys.length} 评分=${scores.slice(0, 4).join(',')}`
    + (flags.length ? '  ⚠ ' + flags.join('；') : '') + (err ? '  错误: ' + err.slice(0, 40) : ''))
}
console.log(bad ? `\n${bad} 张表需要检查` : '\n全部表单方案数与字段覆盖正常')
if (bad) process.exit(1)

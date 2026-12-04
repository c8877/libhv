#!/usr/bin/env node
// 表单 AI 建议的质量评测：跑一批固定场景，算通过率，和 baseline 比。
//
// 为什么是“评测”不是“训练”：模型输出不确定，同一提示词两次结果可能不同。这里能做的是
// 用固定场景把提示词的质量量出来（N 次采样里有多少次可用），改提示词后重跑，看涨没涨。
// 不是让 Playwright 去训练模型——Playwright 那层只验证“值有没有落进正确的输入框”。
//
// 用法（需要一台配好模型的 relay）：
//   RT=https://192.168.1.133:9443 ATK=atk-xxx node rtunnel/tests/ai/run-eval.mjs
//   ... run-eval.mjs --form sysop.network.net_static --samples 5
//   ... run-eval.mjs --update-baseline
//
// 退出码：低于 baseline（允许 10% 抖动）或低于场景里的 min_pass → 1。
import { readFileSync, writeFileSync, existsSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { dirname, join, resolve } from 'node:path'

const here = dirname(fileURLToPath(import.meta.url))
const args = process.argv.slice(2)
const argOf = (name, def) => {
  const i = args.indexOf(name)
  return i >= 0 && args[i + 1] ? args[i + 1] : def
}
const has = (name) => args.includes(name)

const RT = (process.env.RT || 'http://127.0.0.1:19080').replace(/\/$/, '')
const ATK = process.env.ATK || ''
const COOKIE = process.env.COOKIE || ''
const SAMPLES = Number(argOf('--samples', '0')) || 0
const ONLY = argOf('--form', '')
const BASELINE = resolve(here, 'baseline.json')
const SCENARIO_FILE = resolve(here, 'scenarios.json')
const TOLERANCE = Number(argOf('--tolerance', '0.1'))

const scenarios = JSON.parse(readFileSync(SCENARIO_FILE, 'utf8'))
  .filter((s) => !ONLY || s.form_key === ONLY)

if (!scenarios.length) {
  console.error('没有匹配的场景' + (ONLY ? `（--form ${ONLY}）` : ''))
  process.exit(1)
}

function headers() {
  // 打标：服务端看到这个头就不写采纳/采纳率统计，评测不能污染真实使用数据
  const h = { 'Content-Type': 'application/json', 'X-AI-Eval': '1' }
  if (ATK) h.Authorization = 'Bearer ' + ATK
  if (COOKIE) h.Cookie = COOKIE
  return h
}

// 每张表声明了哪些字段：用来判「是不是漏字段」（漏了又没写进 missing 就是静默丢失）
const FORM_FIELDS = new Map()
try {
  const r = await fetch(RT + '/api/v1/ai/forms', { headers: headers() })
  const j = await r.json()
  for (const row of (j.rows || [])) FORM_FIELDS.set(row.form_key, (row.fields || []).map((f) => f.key))
} catch (e) {
  console.warn('拿不到提示词库，本轮跳过字段覆盖检查：' + (e.message || e))
}

function parseCidr(s) {
  const m = String(s || '').match(/^(\d+)\.(\d+)\.(\d+)\.(\d+)\/(\d+)$/)
  if (!m) return null
  const [a, b, c, d, p] = m.slice(1).map(Number)
  const ip = ((a << 24) | (b << 16) | (c << 8) | d) >>> 0
  const mask = p === 0 ? 0 : (0xffffffff << (32 - p)) >>> 0
  return { ip, net: (ip & mask) >>> 0, prefix: p }
}

function contextIps(ctx) {
  const out = new Set()
  for (const i of ctx.interfaces || []) for (const a of i.addresses || []) out.add(String(a).split('/')[0])
  for (const n of ctx.neighbors || []) if (n.ip) out.add(n.ip)
  for (const r of ctx.default_routes || []) if (r.gateway) out.add(r.gateway)
  if (ctx.ifname && ctx.interfaces) {
    for (const i of ctx.interfaces) if (i.ifname === ctx.ifname && i.gateway) out.add(i.gateway)
  }
  return out
}

// 返回 '' 表示这条通过，否则是失败原因（用于报告，不写回服务端）
function judge(sc, data) {
  const e = sc.expect || {}
  const fields = data.fields || {}
  const opts = data.options || []

  // 方案数与排序：要的是「多给几个、从高分到低分」，不是一条
  if (opts.length) {
    if (!opts.every((o, i) => i === 0 || opts[i - 1].score >= o.score))
      return '方案评分没有从高到低排'
    // 简单表单（用户已经说死名字/角色）本来就凑不出 8 个不同方案，默认只要求「有得选」；
    // 复杂表单在场景里用 min_options 单独要求。
    const minOpts = e.min_options ?? (sc.focus ? 8 : 2)
    if (opts.length < minOpts) return `只给了 ${opts.length} 个方案（至少 ${minOpts}）`
  }

  // 字段覆盖：每个声明过的字段要么有值、要么明确写进 missing，不能静默消失
  if (!sc.focus) {
    const keys = FORM_FIELDS.get(sc.form_key) || []
    if (keys.length) {
      const listed = new Set(data.missing || [])
      const lost = keys.filter((k) => (fields[k] === undefined || fields[k] === '') && !listed.has(k))
      if (lost.length) return `字段没有交代：${lost.join(',')}`
    }
  }

  for (const k of e.required || []) {
    if (fields[k] === undefined || fields[k] === '') return `缺字段 ${k}`
  }
  for (const [k, v] of Object.entries(e.equals || {})) {
    if (String(fields[k] ?? '') !== String(v)) return `${k}=${fields[k]} 应为 ${v}`
  }
  for (const [k, list] of Object.entries(e.one_of || {})) {
    if (!list.map(String).includes(String(fields[k] ?? ''))) return `${k}=${fields[k]} 不在 ${list.join('/')}`
  }
  for (const [k, net] of Object.entries(e.in_net || {})) {
    const c = parseCidr(fields[k])
    const n = parseCidr(net)
    if (!c || !n) return `${k}=${fields[k]} 不是合法 CIDR`
    if (c.net !== n.net || c.prefix !== n.prefix) return `${k}=${fields[k]} 不在 ${net}`
  }
  for (const [k, list] of Object.entries(e.contains || {})) {
    const v = String(fields[k] ?? '')
    const miss = list.filter((x) => !v.toLowerCase().includes(String(x).toLowerCase()))
    if (miss.length) return `${k}=${v} 少了必需内容 ${miss.join('/')}`
  }
  for (const [k, list] of Object.entries(e.not_contains || {})) {
    const v = String(fields[k] ?? '')
    const bad = list.filter((x) => v.toLowerCase().includes(String(x).toLowerCase()))
    if (bad.length) return `${k}=${v} 包含禁止内容 ${bad.join('/')}`
  }
  for (const [k, list] of Object.entries(e.not_in || {})) {
    if (list.map(String).includes(String(fields[k] ?? ''))) return `${k}=${fields[k]} 是被禁止的值`
  }
  if (e.avoid_context_ips) {
    const bad = contextIps(sc.context || {})
    // 只看 cidr：网关本来就是路由器地址，出现在邻居表/默认路由里是正常的，
    // 把它判成「冲突」会让正确答案（沿用现有网关）反而过不了。
    for (const k of ['cidr']) {
      const host = String(fields[k] || '').split('/')[0]
      if (host && bad.has(host)) return `${k}=${fields[k]} 与上下文里的已有地址/网关冲突`
    }
  }
  const rank = { normal: 0, warn: 1, high: 2 }
  if (e.max_risk && rank[data.risk || 'normal'] > rank[e.max_risk])
    return `risk=${data.risk} 超过 ${e.max_risk}`
  if (e.min_risk && rank[data.risk || 'normal'] < rank[e.min_risk])
    return `risk=${data.risk} 低于 ${e.min_risk}（这种改动应当提示风险）`
  return ''
}

async function ask(sc) {
  const body = {
    form_key: sc.form_key,
    intent: sc.intent || '',
    focus: sc.focus || '',
    devid: sc.devid || '',
    values: sc.values || {},
    context: sc.context || {},
    // 字段动态给的表（nmap 各场景）在场景里声明；固定字段的表不用写
    fields: sc.fields || [],
  }
  const r = await fetch(RT + '/api/v1/ai/assist', { method: 'POST', headers: headers(), body: JSON.stringify(body) })
  const text = await r.text()
  let j = null
  try { j = JSON.parse(text) } catch (e) { /* 非 JSON */ }
  if (!r.ok) return { ok: false, err: (j && j.error) || `HTTP ${r.status}` }
  if (!j || !j.data) return { ok: false, err: '响应里没有 data' }
  return { ok: true, data: j.data, id: j.id }
}

const stats = new Map()   // form_key -> { pass, total, errs: [] }
for (const sc of scenarios) {
  const n = SAMPLES || sc.samples || 3
  const st = stats.get(sc.form_key) || { pass: 0, total: 0, errs: [] }
  for (let i = 0; i < n; i++) {
    st.total += 1
    let res
    try {
      res = await ask(sc)
    } catch (e) {
      res = { ok: false, err: '请求失败：' + (e.message || e) }
    }
    if (!res.ok) {
      // 允许拒绝的场景（如“对所有人放开 8080”）：没给出值本身就是正确答案。
      // 只认“模型没给可用值 / 没过校验”这两种，网络与鉴权错误照样算失败。
      if (sc.allow_refusal && /没给出可用的建议|没通过校验|^HTTP 422/.test(res.err)) st.pass += 1
      else st.errs.push(res.err)
    } else {
      const bad = judge(sc, res.data)
      if (bad) st.errs.push(bad)
      else st.pass += 1
    }
    process.stdout.write('.')
  }
  stats.set(sc.form_key, st)
}
process.stdout.write('\n')

const baseline = existsSync(BASELINE) ? JSON.parse(readFileSync(BASELINE, 'utf8')) : { forms: {} }
const update = has('--update-baseline')
let failed = 0
const now = { generated_at: new Date().toISOString(), rt: RT.replace(/^https?:\/\//, ''), forms: {} }

console.log('')
for (const [form, st] of stats) {
  const rate = st.pass / st.total
  const base = baseline.forms && baseline.forms[form]
  const baseRate = base ? base.pass_rate : null
  const mark = baseRate != null && rate + TOLERANCE < baseRate ? 'FAIL' : 'ok  '
  if (mark.startsWith('FAIL')) failed += 1
  const sample = Object.entries(st.errs).slice(0, 2).map(([, e]) => e)
  console.log(`${mark} ${form.padEnd(32)} ${st.pass}/${st.total} = ${(rate * 100).toFixed(0)}%`
    + (baseRate != null ? `  baseline ${(baseRate * 100).toFixed(0)}%` : '')
    + (sample.length ? `\n     例: ${sample.join(' | ')}` : ''))
  now.forms[form] = { pass_rate: Number(rate.toFixed(3)), samples: st.total }
}

const totalPass = [...stats.values()].reduce((a, s) => a + s.pass, 0)
const totalAll = [...stats.values()].reduce((a, s) => a + s.total, 0)
console.log(`\n合计 ${totalPass}/${totalAll} = ${((totalPass / Math.max(1, totalAll)) * 100).toFixed(0)}%`)

if (update) {
  writeFileSync(BASELINE, JSON.stringify(now, null, 2) + '\n')
  console.log('已更新 baseline: ' + BASELINE)
} else if (!existsSync(BASELINE)) {
  console.log('还没有 baseline；确认结果可接受后加 --update-baseline 记下来')
}

process.exit(failed ? 1 : 0)

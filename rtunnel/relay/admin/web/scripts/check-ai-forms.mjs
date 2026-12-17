// 校验「提示词库里的字段」和「页面上的表单字段」是否还对得上。
//
// 为什么需要：form_key 和字段名都是字符串。页面把 cidr 改名成 address、或者库里换了
// 一套字段，编译和运行都不会报错——applyAssist 只会静默跳过，用户看到的是「AI 没反应」。
// 这个脚本把这种漂移挡在构建前：库里每个字段，必须能在引用它的 .vue 里找到同名 v-model。
//
// 用法：cd relay/admin/web && npm run check:ai-forms
import { readFileSync, readdirSync, statSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { dirname, join, resolve, relative } from 'node:path'

const here = dirname(fileURLToPath(import.meta.url))
const root = resolve(here, '../../../..')         // rtunnel/
const webSrc = resolve(here, '../src')
const seedFile = join(root, 'relay/admin/backend/ai/ai_forms.cpp')

function walk(dir, out = []) {
  for (const name of readdirSync(dir)) {
    const p = join(dir, name)
    if (statSync(p).isDirectory()) walk(p, out)
    else if (name.endsWith('.vue')) out.push(p)
  }
  return out
}

// 从 kFormSeeds 里取 form_key、字段与预设议题：
// 每张表有 3 段 R"TXT(...)TXT"（提示词、字段、chips），按数组形状区分。
function parseSeeds(src) {
  const start = src.indexOf('const FormSeed kFormSeeds[] = {')
  const end = src.indexOf('\n};', start)
  if (start < 0 || end < 0) return []
  const body = src.slice(start, end)
  const seeds = []
  for (const block of body.split(/\n    \{\n/).slice(1)) {
    const km = block.match(/^\s*"([a-z0-9][a-z0-9._-]*)",/)
    if (!km) continue
    const txts = [...block.matchAll(/R"TXT\(([\s\S]*?)\)TXT"/g)].map((m) => m[1])
    const parsed = txts.map((t) => {
      try { return JSON.parse(t) } catch (e) { return null }
    })
    const fieldsArr = parsed.find((x) => Array.isArray(x) && x.every((y) => y && typeof y.key === 'string'))
    const chipsArr = parsed.reverse().find((x) => Array.isArray(x) && x.every((y) => typeof y === 'string'))
    const at = src.indexOf(block)
    seeds.push({
      key: km[1],
      fields: fieldsArr ? fieldsArr.map((f) => f.key) : [],
      chips: chipsArr || [],
      line: src.slice(0, at).split('\n').length,
    })
  }
  return seeds
}

const seeds = parseSeeds(readFileSync(seedFile, 'utf8'))
if (!seeds.length) {
  console.error('[ai-forms] 没能从 ai_forms.cpp 解析出任何内置表单，检查 kFormSeeds 格式')
  process.exit(1)
}

// 页面里出现的 form-key（静态属性 + 计算属性里的字符串字面量）
const seedKeys = new Set(seeds.map((s) => s.key))
const pages = new Map()   // file -> { keys:Set, models:Set }
for (const file of walk(webSrc)) {
  const src = readFileSync(file, 'utf8')
  const keys = new Set()
  for (const m of src.matchAll(/(?<!:)form-key="([^"]+)"/g)) keys.add(m[1])
  for (const m of src.matchAll(/'([a-z0-9][a-z0-9._-]*)'/g)) {
    if (seedKeys.has(m[1])) keys.add(m[1])
  }
  // 表单模型上的字段名：v-model="dlg.cidr" / v-model="obj['x']"
  const models = new Set()
  for (const m of src.matchAll(/v-model(?::[\w-]+)?="\s*[A-Za-z_$][\w$]*\.([A-Za-z_][\w]*)"/g)) models.add(m[1])
  for (const m of src.matchAll(/v-model(?::[\w-]+)?="\s*[A-Za-z_$][\w$]*\['([\w-]+)'\]"/g)) models.add(m[1])
  pages.set(file, { keys, models })
}

// 插件表单不在 .vue 里：schema 是插件 .cpp 里内嵌的 JSON。这里按「一个表单卡」
// 单独校验，避免同一文件里另一张表的字段把缺失项掩盖掉。
const pluginDir = join(root, 'agent/plugins')
function pluginFiles(dir, out = []) {
  for (const name of readdirSync(dir)) {
    const p = join(dir, name)
    if (statSync(p).isDirectory()) pluginFiles(p, out)
    else if (name.endsWith('.cpp')) out.push(p)
  }
  return out
}
for (const file of pluginFiles(pluginDir)) {
  const src = readFileSync(file, 'utf8')
  // 有的插件在代码里拼 schema（场景多、字段重复），静态 JSON 扫不到；
  // 只要源码里出现 card["ai_form"] = "..." 就算这张表接上了 AI。
  for (const m of src.matchAll(/\["ai_form"\]\s*=\s*"([^"]+)"/g)) {
    pages.set(file + '#ai:' + m[1], { keys: new Set([m[1]]), models: new Set() })
  }
  for (const m of src.matchAll(/R"JSON\(([\s\S]*?)\)JSON"/g)) {
    let ui = null
    try { ui = JSON.parse(m[1]) } catch (e) { continue }
    if (!ui || !Array.isArray(ui.nav)) continue
    for (const nav of ui.nav) {
      for (const card of nav.cards || []) {
        if (!card || (card.type !== 'form' && card.type !== 'console') || !card.ai_form) continue
        const keys = new Set([card.ai_form])
        // ai_map / ai_focus 声明了「提示词字段 ↔ 表单字段」的改名，两边都算这张表能接住的字段
        const models = new Set((card.fields || []).map((f) => f && f.key).filter(Boolean))
        for (const k of Object.keys(card.ai_map || {})) models.add(k)
        for (const f of card.fields || []) if (f && f.ai_focus) models.add(f.ai_focus)
        pages.set(file + '#' + (card.id || nav.id || 'form'), { keys, models })
      }
    }
  }
}

let errors = 0
let warns = 0
const err = (msg) => { errors++; console.error('FAIL ' + msg) }
const warn = (msg) => { warns++; console.warn('warn ' + msg) }

// 1) 库里每张表都要有页面在用
for (const s of seeds) {
  const users = [...pages.entries()].filter(([, p]) => p.keys.has(s.key))
  if (!users.length) {
    err(`${s.key}（ai_forms.cpp:${s.line}）没有任何页面用 form-key 引用`)
    continue
  }
  // 2) 库里每个字段，都要能在同一页面找到同名 v-model
  const missingAll = s.fields.filter((f) => !users.some(([, p]) => p.models.has(f)))
  if (missingAll.length) {
    const where = users.map(([f]) => relative(webSrc, f)).join('、')
    err(`${s.key} 的字段 ${missingAll.join('、')} 在 ${where} 里找不到对应的 v-model`)
  }
  // 3) 打开 ✦ 就能选的预设议题：每张表 10 条，且不能是空串
  if (s.chips.length < 10) {
    err(`${s.key} 只有 ${s.chips.length} 条预设议题（chips），要求 10 条`)
  }
  for (const c of s.chips) {
    if (!String(c).trim()) err(`${s.key} 的预设议题里有空条目`)
  }
}

// 3) 页面用了库里没有的 key：允许（自定义行），但要提示会退回通用提示词
for (const [file, p] of pages.entries()) {
  for (const k of p.keys) {
    if (!seedKeys.has(k)) {
      warn(`${relative(webSrc, file)} 用了 ${k}，但内置种子里没有；库里若也没登记会退回通用提示词`)
    }
  }
}

// 4) 字段级提示词的手写覆盖必须指向真实存在的表单和字段（写错只会静默退回通用模板）
const seedSrc = readFileSync(seedFile, 'utf8')
const ovStart = seedSrc.indexOf('kFieldPromptOverrides[]')
const ovEnd = ovStart < 0 ? -1 : seedSrc.indexOf('\n};', ovStart)
const byKey = new Map(seeds.map((s) => [s.key, s]))
if (ovStart >= 0 && ovEnd > ovStart) {
  const block = seedSrc.slice(ovStart, ovEnd)
  for (const m of block.matchAll(/\{"([a-z0-9][a-z0-9._-]*)",\s*"([a-z_]+)"/g)) {
    const [, form, field] = m
    const s = byKey.get(form)
    if (!s) err(`字段级提示词指向了不存在的表单 ${form}`)
    else if (!s.fields.includes(field)) err(`${form} 的字段级提示词指向了不存在的字段 ${field}`)
  }
}

console.log(`[ai-forms] ${seeds.length} 张内置表单，${pages.size} 个 .vue，`
  + (errors ? `${errors} 个错误` : '字段与页面一致') + (warns ? `，${warns} 条提示` : ''))
if (errors) process.exit(1)

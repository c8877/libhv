// 把 /api/v1/ai/assist 的建议写回页面上的表单模型。
//
// 一张表只要有 v-model 的字段，就能用 form-key 接上 AI；写回这一步不应该每张表抄一遍，
// 所以统一在这里做：只写模型里真实存在的 key、按字段类型转一次、可选做范围裁剪。
//
//   applyAssist(dlg, result)
//   applyAssist(dlg, result, { map: { cidr: 'address' } })
//   applyAssist(dlg, result, { ints: ['rollback'], bools: ['usesPid'], clamp: { rollback: [0, 900] } })
//   applyAssist(dlg, result, { arrays: ['script_groups'], arrayOptions: { script_groups: ['safe', 'vuln'] } })
//
// 返回 { applied, skipped }。skipped 非空说明提示词库里的 key 和页面模型对不上
// （改了字段名、或库里的字段是给别的页面用的），这种情况必须提示出来，
// 否则用户看到的是“AI 没反应”，而日志里一切正常。
import { ElMessage } from 'element-plus'
import { Api } from '@/shared/api'

export function applyAssist(target, result, opts = {}) {
  if (!target || !result) return { applied: 0, skipped: [] }
  const src = result.fields || {}
  const map = opts.map || {}
  const ints = new Set(opts.ints || [])
  const bools = new Set(opts.bools || [])
  // 多选框组：模型给的是逗号/空格分隔的几个值，写回数组；给了候选就只留候选里的
  const arrays = new Set(opts.arrays || [])
  const arrayOptions = opts.arrayOptions || {}
  const clamp = opts.clamp || {}
  const skipped = []
  let applied = 0
  for (const key of Object.keys(src)) {
    const field = map[key] || key
    if (!(field in target)) {
      skipped.push(key)
      continue
    }
    let v = src[key]
    if (v === undefined || v === null || v === '') continue
    if (ints.has(key)) {
      const num = Number(v)
      if (!Number.isFinite(num)) {
        skipped.push(key)
        continue
      }
      v = Math.round(num)
    } else if (bools.has(key)) {
      v = v === true || v === 'true' || v === 1 || v === '1'
    } else if (arrays.has(key)) {
      const allowed = arrayOptions[key]
      const list = String(v).split(/[,\s]+/).map((s) => s.trim()).filter(Boolean)
        .filter((x) => !allowed || allowed.includes(x))
      if (!list.length) continue
      v = list
    } else {
      v = String(v)
    }
    const range = clamp[key]
    if (range && typeof v === 'number') v = Math.max(range[0], Math.min(range[1], v))
    target[field] = v
    applied += 1
  }
  if (skipped.length) {
    // 不是致命错误：把对不上的字段名说清楚，方便改库或改页面
    ElMessage.warning('AI 建议里有表单上没有的字段：' + skipped.join('、'))
    console.warn('[ai-assist] 未写入的字段（提示词库与表单模型不一致）:', skipped)
  }
  return { applied, skipped }
}

// 字段级只填一个字段时用：服务端已经收窄，这里再确认一次，避免顺手改整张表
export function applyAssistOne(target, result, key, opts = {}) {
  if (!target || !result || !result.fields) return { applied: 0, skipped: [] }
  const one = result.fields[key]
  if (one === undefined) return { applied: 0, skipped: [] }
  return applyAssist(target, { ...result, fields: { [key]: one } }, opts)
}

// ---------------------------------------------------------------------------
// 改后编辑率：填入只是第一步，用户提交时值被改成什么才是提示词质量的真实反馈。
// apply 时把建议原样记下，提交时对比；只有「提交了、又和拿到的不一样」才有信息量。
const pending = new Map() // formKey -> { id, fields }

export function rememberAssist(formKey, id, fields) {
  if (!formKey || !id || !fields) return
  pending.set(formKey, { id, fields: { ...fields } })
}

// values 传弹窗的表单模型（form key 与建议一致，页面改了名的字段对不上就跳过）
export function noteAssistSubmit(formKey, values) {
  const p = pending.get(formKey)
  if (!p || !values) return
  pending.delete(formKey)
  const changed = []
  for (const [k, v] of Object.entries(p.fields)) {
    if (!(k in values)) continue
    // 多选框组在表单里是数组、在建议里是空格分隔的字符串，比较前先统一
    const cur = Array.isArray(values[k]) ? values[k].join(' ') : String(values[k] ?? '')
    if (cur !== String(v)) changed.push(k)
  }
  if (!changed.length) return
  // 统计用，失败不影响提交
  Api.post('/api/v1/ai/assist/edited', { id: p.id, changed }).catch(() => {})
}

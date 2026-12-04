// 把 /api/v1/ai/assist 的建议写回页面上的表单模型。
//
// 一张表只要有 v-model 的字段，就能用 form-key 接上 AI；写回这一步不应该每张表抄一遍，
// 所以统一在这里做：只写模型里真实存在的 key、按字段类型转一次、可选做范围裁剪。
//
//   applyAssist(dlg, result)
//   applyAssist(dlg, result, { map: { cidr: 'address' } })
//   applyAssist(dlg, result, { ints: ['rollback'], bools: ['usesPid'], clamp: { rollback: [0, 900] } })
//
// 返回实际写入的字段数，调用方据此决定要不要提示「已填入」。
export function applyAssist(target, result, opts = {}) {
  if (!target || !result) return 0
  const src = result.fields || {}
  const map = opts.map || {}
  const ints = new Set(opts.ints || [])
  const bools = new Set(opts.bools || [])
  const clamp = opts.clamp || {}
  let n = 0
  for (const key of Object.keys(src)) {
    const field = map[key] || key
    if (!(field in target)) continue          // 表单上没有这个字段，宁可不写
    let v = src[key]
    if (v === undefined || v === null || v === '') continue
    if (ints.has(key)) {
      const num = Number(v)
      if (!Number.isFinite(num)) continue
      v = Math.round(num)
    } else if (bools.has(key)) {
      v = v === true || v === 'true' || v === 1 || v === '1'
    } else {
      v = String(v)
    }
    const range = clamp[key]
    if (range && typeof v === 'number') v = Math.max(range[0], Math.min(range[1], v))
    target[field] = v
    n += 1
  }
  return n
}

// 字段级只填一个字段时用：服务端已经收窄，这里再确认一次，避免顺手改整张表
export function applyAssistOne(target, result, key, opts = {}) {
  if (!target || !result || !result.fields) return 0
  const one = result.fields[key]
  if (one === undefined) return 0
  return applyAssist(target, { ...result, fields: { [key]: one } }, opts)
}

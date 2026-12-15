// 设备表格的分页多选：表格开了 reserve-selection，跨页保留已选。
// 本页取消的从集合里删、本页选中的加进去，别的页保留。
export function selectPageRows(selected, pageRows, pickedRows) {
  const picked = new Set(pickedRows.map((r) => r.devid))
  const next = new Set(selected)
  for (const id of pageRows.map((r) => r.devid)) {
    if (!picked.has(id)) next.delete(id)
  }
  picked.forEach((id) => next.add(id))
  return next
}

// 路由带 devids 预选：设备可能不在当前页，只对渲染出来的行打勾，
// 其余留在集合里后续翻页/提交时仍算已选。ok(row) 过滤不可选的行（如架构不匹配）。
export function checkPresetRows(table, pageRows, preset, ok) {
  if (!preset.size || !table) return
  for (const row of pageRows) {
    if (preset.has(row.devid) && (!ok || ok(row))) table.toggleRowSelection(row, true)
  }
}

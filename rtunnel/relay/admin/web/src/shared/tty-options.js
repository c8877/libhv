// 串口候选（DictChips）：权限字典 + 设备上报串口 + 自动发现 + sysinfo.serial 合并去重。
// 管理台设备页（能力配置）与本地页 / 监控面板共用同一份拼装规则。
export function buildTtyOptions(dictTtys, ttys, discovered, serial) {
  const out = []
  const seen = new Set()
  const push = (path, label, enabled) => {
    if (!path || seen.has(path)) return
    seen.add(path)
    out.push({ key: 't' + path, label: label || path, sub: path, values: [path], enabled })
  }
  for (const it of dictTtys || []) push(String(it.value || ''), it.name, !!it.enabled)
  for (const t of ttys || []) push(t.path, t.alias, t.enabled !== false)
  for (const d of discovered || []) push(d.path, '', true)
  for (const s of serial || []) push(s.path, s.alias, s.enabled !== false)
  return out
}

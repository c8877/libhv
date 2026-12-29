// 插件动作与作业结果的共用定义。
// 仓库页、插件详情页、作业表都从这里取，避免"卸载/移除"这种词在多处各写一遍。
export const ACTIONS = [
  { value: 'install', label: '安装 / 升级' },
  { value: 'load', label: '加载' },
  { value: 'enable', label: '开机自启' },
  { value: 'unload', label: '卸载' },
  { value: 'uninstall', label: '移除' },
  { value: 'reload', label: '重新加载' },
  { value: 'delete', label: '删除插件' },
  { value: 'delete_version', label: '删除版本' },
  { value: 'rollback', label: '回滚到上一版' },
  { value: 'activate', label: '切换版本' },
]

// 批量部署只给安全动作：一次误点删掉一批插件没法回滚
export const BATCH_ACTIONS = ACTIONS.filter((a) =>
  ['install', 'enable', 'load', 'unload', 'reload'].includes(a.value))

export function actionLabel(a) {
  const m = Object.fromEntries(ACTIONS.map((x) => [x.value, x.label]))
  return m[a] || a
}

export function relayPluginStatus(item) {
  if (!item) return { label: '未安装', type: 'info' }
  if (item.error) return { label: '异常', type: 'danger' }
  if (!item.enabled) return { label: '已停用', type: 'info' }
  if (item.loaded) return { label: '已加载', type: 'success' }
  return { label: '空闲待命', type: 'info' }
}

export function isDone(st) {
  return ['success', 'failed', 'timeout', 'canceled'].includes(st)
}

export function isFailed(st) {
  return st === 'failed' || st === 'timeout'
}

export function statusType(st) {
  if (st === 'success') return 'success'
  if (st === 'failed' || st === 'timeout') return 'danger'
  if (st === 'canceled') return 'info'
  return 'warning'
}

export function statusLabel(st, phase) {
  if (st === 'running') return phase === 'pushing' ? '推送中' : '执行中'
  const m = { queued: '排队', success: '成功', failed: '失败', timeout: '超时', canceled: '取消' }
  return m[st] || st
}

// 作业失败原因先给人话，原始串留在 tooltip 里
export function jobError(err) {
  const e = String(err || '')
  if (/sha256 mismatch/i.test(e)) return '包校验失败（传输损坏）'
  if (/no space|ENOSPC/i.test(e)) return '设备空间不足'
  if (/forbidden|无权限|permission/i.test(e)) return '无权限'
  if (/offline|离线|不在线/i.test(e)) return '设备离线'
  if (/timeout|超时/i.test(e)) return '执行超时'
  if (/not found|不存在/i.test(e)) return '设备上没有该插件'
  return e
}

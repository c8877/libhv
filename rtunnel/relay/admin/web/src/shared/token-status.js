// 接入 Token 的状态/到期展示：Token 列表页与账号详情页共用一套文案与颜色。
import { time } from './utils.js'

export function tokenStatusText(s) {
  return { active: '启用', disabled: '停用', revoked: '已吊销' }[s] || s
}

export function tokenStatusType(s) {
  return { active: 'success', disabled: 'info', revoked: 'danger' }[s] || 'info'
}

export function tokenExpiryText(ms) {
  if (!ms) return '永久'
  if (Date.now() >= ms) return '已过期'
  return time(ms)
}

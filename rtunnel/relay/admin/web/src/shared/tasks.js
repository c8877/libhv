// 任务（file/ota/relay/deploy）共用的状态文案、可操作判断与进度
import { ElMessageBox } from 'element-plus'

const TASK_STATUS = {
  scheduled: ['等待开始', 'warning'],
  waiting: ['等下一批', 'info'],      // relay 批次内：还没轮到这一波
  queued: ['排队中', 'warning'],
  pending: ['待设备上线', 'info'],     // relay：设备离线/发送失败，等重连
  running: ['进行中', 'warning'],
  // 这三个只会出现在旧库里；启动迁移会把它们搬进 progress.phase
  verifying: ['版本校验', 'warning'],
  installing: ['安装中', 'warning'],
  confirming: ['等待重启', 'warning'],
  success: ['成功', 'success'],
  failed: ['失败', 'danger'],
  timeout: ['超时', 'danger'],
  canceled: ['已取消', 'info'],
  conflict: ['冲突', 'warning'],
  unsupported: ['不支持 OTA', 'info'],
  paused: ['已暂停', 'info'],
  partial: ['部分完成', 'warning'],
}

const UNKNOWN = ['未知', 'warning']

// OTA 阶段：status 始终 running，阶段在 progress.phase / 接口摊平的 phase 字段
const TASK_PHASE = {
  verifying: '版本校验',
  installing: '安装中',
  confirming: '等待重启',
}

export function taskStatusText(s, phase) {
  if (s === 'running' && TASK_PHASE[phase]) return TASK_PHASE[phase]
  return (TASK_STATUS[s] || UNKNOWN)[0]
}

export function taskStatusType(s, phase) {
  if (s === 'running' && TASK_PHASE[phase]) return 'warning'
  return (TASK_STATUS[s] || UNKNOWN)[1]
}

const TASK_KIND = {
  file: ['文件', 'info'],
  ota: ['OTA', 'warning'],
  relay: ['中继下发', 'success'],
  deploy: ['部署', 'primary'],
}

export function taskKindText(k) {
  return (TASK_KIND[k] || [k || '—'])[0]
}

export function taskKindType(k) {
  return (TASK_KIND[k] || ['info'])[1]
}

// 文件/OTA 的行就是一次投递；中继是整批、部署是单条作业，取消走各自接口（见 taskCancelPath）
export function taskIsFileLike(kind) {
  return kind === 'file' || kind === 'ota'
}

// 取消的粒度按 kind 不同：文件/OTA 是单行，中继是整批，部署作业是单条
export function taskCanCancel(status, kind, batchId) {
  if (taskIsFileLike(kind)) return ['scheduled', 'queued', 'running'].includes(status)
  if (kind === 'relay') return !!batchId && ['scheduled', 'running', 'paused', 'queued'].includes(status)
  if (kind === 'deploy') return ['queued', 'running'].includes(status)
  return false
}

export function taskCancelPath(t) {
  if (taskIsFileLike(t.kind)) return '/api/v1/distributions/' + t.id + '/cancel'
  if (t.kind === 'relay' && t.batch_id) return '/api/v1/relay-sync/tasks/' + t.batch_id + '/cancel'
  if (t.kind === 'deploy') return '/api/v1/deploy/jobs/' + t.id + '/cancel'
  return ''
}

export function taskCanRetry(status, kind) {
  if (!taskIsFileLike(kind)) return false
  if (status === 'failed') return true
  return kind === 'ota' && ['timeout', 'conflict', 'unsupported', 'canceled'].includes(status)
}

// 一行任务的“内容”：文件/OTA 是文件名，部署是组件+版本，中继是列表下发
export function taskContent(t) {
  const p = t.payload || {}
  if (t.kind === 'deploy') return [p.component, p.version].filter(Boolean).join(' ') || '部署'
  if (t.kind === 'relay') return '中继列表下发'
  return p.file || '—'
}

export function taskPercent(task) {
  // 统一任务行把进度放在 payload/progress；OTA 页仍读分发接口的平铺字段
  const p = task.payload || {}
  const g = task.progress || {}
  const size = Number(p.size != null ? p.size : task.file_size) || 0
  const sent = Number(g.sent != null ? g.sent : task.sent) || 0
  if (task.status === 'success') return 100
  if (task.phase || g.phase) return 100
  if (!size) return 0
  return Math.min(100, Math.floor((sent * 100) / size))
}

// 返回新的截止时间（毫秒）；用户取消时返回 0
export async function askExtendDeadline() {
  let hours
  try {
    const r = await ElMessageBox.prompt('新的截止时间 = 现在 + N 小时（最多 24）', '延长截止时间', {
      inputValue: '24',
      inputPattern: /^([1-9]|1[0-9]|2[0-4])$/,
      inputErrorMessage: '请输入 1-24',
      confirmButtonText: '延长',
      cancelButtonText: '取消',
    })
    hours = Number(r.value)
  } catch (e) {
    return 0
  }
  return Date.now() + hours * 3600 * 1000
}

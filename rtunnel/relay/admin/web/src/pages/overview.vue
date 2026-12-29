<template>
  <div>
    <el-alert v-if="dashError" class="load-err" type="error" :closable="false" show-icon>
      <template #title>
        <span class="err-line">
          仪表盘数据刷新失败：{{ dashError }}
          <el-button link type="primary" size="small" @click="retryAll">重试</el-button>
        </span>
      </template>
    </el-alert>

    <!-- 待处理：仪表盘先回答“现在有没有事要做”，再回答“有多少” -->
    <div v-if="todoTiles.length" class="panel todo">
      <div class="panel-head">
        <h2>待处理</h2>
        <el-tag v-if="todoTotal === 0" type="success" size="small" effect="plain">全部处理完</el-tag>
        <span v-else class="muted">{{ todoTotal }} 项需要看一眼</span>
        <span class="spacer" />
        <span class="muted">15s 自动刷新</span>
      </div>
      <div class="tiles">
        <router-link v-for="t in todoTiles" :key="t.key" :to="t.to" class="tile-link">
          <el-card shadow="never" class="tile" :class="{ hot: t.value > 0 }">
            <el-statistic :value="t.value" :title="t.label" />
            <div class="tile-hint">{{ t.value > 0 ? t.hint : t.zero }}</div>
          </el-card>
        </router-link>
      </div>
    </div>

    <!-- 常用入口：仪表盘只列功能入口，具体操作在各自页面完成 -->
    <div v-if="quickEntries.length" class="panel">
      <div class="panel-head">
        <h2>常用入口</h2>
        <span class="muted">直接进入对应功能页面</span>
      </div>
      <div class="quick">
        <router-link v-for="q in quickEntries" :key="q.to" class="quick-card" :to="q.to">
          <el-icon class="qc-icon"><component :is="iconOf(q.icon)" /></el-icon>
          <div class="qc-body">
            <div class="qc-t">{{ q.title }}</div>
            <div class="qc-desc">{{ q.desc }}</div>
          </div>
          <el-icon class="qc-arrow"><component :is="iconOf('TopRight')" /></el-icon>
        </router-link>
      </div>
    </div>

    <div class="cards">
      <router-link v-for="s in stats" :key="s.label" :to="s.to" class="stat-link">
        <el-card shadow="never" class="stat">
          <el-statistic :value="s.value" :title="s.label" />
        </el-card>
      </router-link>
    </div>

    <div class="cols">
      <div class="panel">
        <div class="panel-head">
          <h2>实时事件</h2>
          <el-tag size="small" :type="sseState === 'open' ? 'success' : (sseState === 'connecting' ? 'info' : 'warning')">
            {{ sseText }}
          </el-tag>
          <span class="spacer" />
          <span class="muted">新事件在上</span>
          <el-button text size="small" @click="events = []">清空</el-button>
        </div>
        <div class="evt-list">
          <div v-for="e in events" :key="e.seq" class="evt">
            <span class="evt-time">{{ time(e.ts) }}</span>
            <el-tag size="small" :type="tagType(e.type)" effect="plain">{{ label(e.type) }}</el-tag>
            <span class="evt-text">{{ text(e) }}</span>
          </div>
          <div v-if="!events.length" class="muted evt-empty">
            等待事件…（设备上下线、会话、审计、告警、任务都会出现在这里）
          </div>
        </div>
      </div>

      <div class="panel">
        <div class="panel-head">
          <h2>运行信息</h2>
          <span class="spacer" />
          <span class="muted">5s</span>
        </div>
        <el-descriptions v-if="o" :column="1" border size="small">
          <el-descriptions-item label="版本">{{ o.version }}</el-descriptions-item>
          <el-descriptions-item label="运行时长">{{ duration(o.uptime_ms) }}</el-descriptions-item>
          <el-descriptions-item label="mTLS">
            <el-tag :type="o.mtls ? 'success' : 'warning'" size="small">{{ o.mtls ? '开启' : '关闭' }}</el-tag>
          </el-descriptions-item>
          <el-descriptions-item label="ACL">
            <el-tag :type="o.allow_all ? 'warning' : 'primary'" size="small">
              {{ o.allow_all ? 'allow-all' : '按表授权' }}
            </el-tag>
          </el-descriptions-item>
        </el-descriptions>
        <el-skeleton v-else :rows="2" animated />
      </div>
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useRouter } from 'vue-router'
import { Api } from '@/shared/api.js'
import { can, overview, relayUpdate } from '@/shared/store.js'
import { bytes, duration, time } from '@/shared/utils.js'
import { usePolling } from '@/shared/usePolling.js'
import { iconOf } from '@/shared/icons.js'
import { canVisit } from '@/shared/nav.js'

const router = useRouter()
const o = ref(overview.data)
// 常用功能区入口：只做导航，表单与操作留在对应页面；按页面权限过滤
const QUICK_ENTRIES = [
  { title: '部署安装', desc: '生成一次性安装命令、下载安装包', to: '/deploy', icon: 'UploadFilled', perm: 'deploy.read' },
  { title: '设备管理', desc: '查看设备状态、详情、终端与文件', to: '/agents', icon: 'Monitor', perm: 'device.view' },
  { title: 'Agent 升级', desc: '按架构选择安装包做 OTA 升级', to: '/ota', icon: 'Refresh',
    perm: ['dist.write', 'device.view', 'repo.read'] },
  { title: '文件仓库', desc: '安装包、客户端与插件的上传下载', to: '/files', icon: 'FolderOpened', perm: 'repo.read' },
  { title: router.resolve('/relay-plugins').meta.title, desc: '打开当前 Relay 已安装的插件功能', to: '/relay-plugins', icon: 'Cpu' },
  { title: '插件中心', desc: 'Agent / Relay / Client 插件的仓库、版本与部署', to: '/plugins', icon: 'Box', perm: 'plugin.read' },
  { title: '任务中心', desc: '分发、OTA 与插件部署任务', to: '/tasks', icon: 'List', perm: 'dist.read' },
  { title: '批量分发', desc: '向多台设备下发文件或命令', to: '/distribute', icon: 'Upload', perm: 'dist.write' },
  { title: 'AI 助手', desc: '平台巡检、查询与操作辅助', to: '/assistant', icon: 'ChatDotRound', perm: 'ai.chat' },
]
const quickEntries = computed(() => QUICK_ENTRIES.filter((e) => {
  if (!e.perm) return canVisit(e.to, can)
  const ps = Array.isArray(e.perm) ? e.perm : [e.perm]
  return ps.every((p) => can(p))
}))

// ---------------------------------------------------------------- 待处理
const todo = ref({ alerts: 0, pending: 0, failed: 0, certs: 0 })

const todoTiles = computed(() => {
  const t = todo.value
  const out = []
  if (can('alert.read')) {
    out.push({ key: 'alerts', value: t.alerts, label: '未确认告警', to: '/alerts',
      hint: '设备离线 / 证书到期 / 任务失败', zero: '没有未确认的告警' })
  }
  if (can('device.exec')) {
    out.push({ key: 'pending', value: t.pending, label: '待审批作业', to: '/operations',
      hint: '高风险命令等你批准', zero: '没有待审批的命令' })
  }
  if (can('dist.read')) {
    out.push({ key: 'failed', value: t.failed, label: '失败任务', to: '/tasks',
      hint: '分发 / OTA 需要重试', zero: '没有失败的任务' })
  }
  if (can('cert.read')) {
    out.push({ key: 'certs', value: t.certs, label: '证书将过期', to: '/certs',
      hint: '30 天内到期，建议续签', zero: '证书都在有效期内' })
  }
  if (can('system.update')) {
    const u = relayUpdate.data || {}
    const has = !!(u.update_available && u.latest)
    out.push({
      key: 'relayUpdate', value: has ? 1 : 0, label: 'relay 新版本', to: '/relay-update',
      hint: u.latest ? `当前 v${u.version || ''} → 仓库最新 v${u.latest}` : '仓库里有新版本 relay 包',
      zero: u.latest ? `当前 v${u.version || ''} 已是最新` : '仓库里没有新的 relay 包',
    })
  }
  return out
})

const todoTotal = computed(() => todoTiles.value.reduce((n, t) => n + (t.value || 0), 0))

async function loadTodo() {
  const asks = [
    ['alerts', can('alert.read') ? Api.get('/api/v1/alerts?state=open&limit=1') : null],
    ['pending', can('device.exec') ? Api.get('/api/v1/operations?status=pending_approval&limit=1') : null],
    ['failed', can('dist.read') ? Api.get('/api/v1/distributions/summary') : null],
    ['certs', can('cert.read') ? Api.get('/api/v1/certs') : null],
  ]
  const res = await Promise.allSettled(asks.filter((a) => a[1]).map((a) => a[1]))
  let i = 0
  const next = { alerts: 0, pending: 0, failed: 0, certs: 0 }
  for (const [key, req] of asks) {
    if (!req) continue
    const r = res[i++]
    if (r.status !== 'fulfilled') throw r.reason   // 部分失败：保留旧值并提示，别把 0 当「没有」
    const v = r.value
    if (key === 'alerts') next.alerts = (v && v.counts && v.counts.open) || 0
    else if (key === 'pending') next.pending = (v && v.total) || 0
    else if (key === 'failed') next.failed = (v && v.failed) || 0
    else next.certs = Array.isArray(v) ? v.filter((c) => c.status === 'expiring').length : 0
  }
  todo.value = next
}

const stats = computed(() => {
  const d = o.value || {}
  return [
    { label: '在线设备', value: d.agents ?? '—', to: '/agents' },
    { label: '在线客户端', value: d.clients ?? '—', to: '/clients' },
    { label: '活跃会话', value: d.streams ?? '—', to: '/streams' },
    { label: '累计下行', value: d.bytes_in != null ? bytes(d.bytes_in) : '—', to: '/usage' },
    { label: '累计上行', value: d.bytes_out != null ? bytes(d.bytes_out) : '—', to: '/usage' },
  ]
})

async function pull() {
  overview.data = await Api.get('/api/v1/overview')
  o.value = overview.data
}

const { error: pullError, refresh: retryPull } = usePolling(pull, { interval: 5000 })
const { error: todoError, refresh: retryTodo } = usePolling(loadTodo, { interval: 15000, backoffMax: 60000 })
const dashError = computed(() => pullError.value || todoError.value)
function retryAll() {
  retryPull()
  retryTodo()
}

// ---------------------------------------------------------------- 实时事件
// SSE 用浏览器 Cookie 鉴权（管理台会话），断线由 EventSource 自动重连，
// 服务端按 Last-Event-ID 续传，不会丢事件。
const events = ref([])
const sseState = ref('connecting')
let es = null

const sseText = computed(() => ({
  open: '已连接', connecting: '连接中', error: '已断开，重试中',
}[sseState.value] || sseState.value))

const LABELS = {
  'device.online': '上线', 'device.offline': '离线',
  'stream.open': '会话建立', 'stream.close': '会话结束',
  audit: '审计', alert: '告警',
  'task.success': '任务成功', 'task.failed': '任务失败',
  'bus.dropped': '事件丢弃', 'bus.lost': '事件空洞',
}
function label(t) { return LABELS[t] || t }
function tagType(t) {
  if (t === 'device.offline' || t === 'task.failed' || t === 'alert') return 'danger'
  if (t === 'device.online' || t === 'task.success') return 'success'
  if (t === 'stream.open') return 'primary'
  return 'info'
}
function text(e) {
  const d = e.data || {}
  if (e.type === 'stream.open' || e.type === 'stream.close') {
    const parts = [d.devid, d.kind, d.port ? ':' + d.port : '']
    if (e.type === 'stream.close') {
      if (d.bytes_down != null) parts.push('↓' + bytes(d.bytes_down))
      if (d.duration_ms != null) parts.push(duration(d.duration_ms))
    }
    return parts.filter(Boolean).join(' ')
  }
  if (e.type === 'audit') {
    return [d.actor, d.action, d.target_id, d.detail].filter(Boolean).join(' · ')
  }
  if (e.type === 'alert') return [d.level, d.title, d.text].filter(Boolean).join(' · ')
  if (e.type.startsWith('task.')) {
    return ['任务#' + d.task_id, d.devid, d.kind, d.status, d.error].filter(Boolean).join(' ')
  }
  if (d.devid) return [d.devid, d.version, d.error].filter(Boolean).join(' ')
  return JSON.stringify(d)
}

function onEvent(ev) {
  let data = {}
  try { data = JSON.parse(ev.data || '{}') } catch (e) { data = {} }
  events.value.unshift({
    seq: ev.lastEventId ? Number(ev.lastEventId) : Date.now(),
    type: ev.type,
    ts: data.ts || Date.now(),
    data,
  })
  if (events.value.length > 100) events.value.length = 100
}

function connect() {
  if (typeof EventSource === 'undefined') { sseState.value = 'error'; return }
  es = new EventSource('/api/v1/events')
  es.onopen = () => { sseState.value = 'open' }
  es.onerror = () => { sseState.value = 'error' }   // 浏览器会自己重连
  es.addEventListener('hello', () => { sseState.value = 'open' })   // hello 只用来确认连通
  for (const t of Object.keys(LABELS)) {
    es.addEventListener(t, onEvent)
  }
}

onMounted(() => {
  connect()
})
onBeforeUnmount(() => {
  if (es) { es.close(); es = null }
})
</script>

<style scoped>
.load-err { margin-bottom: 14px; }
.err-line { display: inline-flex; align-items: center; gap: 8px; }
/* 待处理 */
.tiles {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(180px, 1fr));
  gap: 12px;
}
.tile-link { display: block; min-width: 0; text-decoration: none; color: inherit; }
.tile { height: 100%; transition: border-color 0.15s ease, background 0.15s ease; }
.tile :deep(.el-card__body) { padding: 14px 16px; }
.tile :deep(.el-statistic__head) { font-size: 13px; color: var(--el-text-color-regular); margin-bottom: 2px; }
.tile :deep(.el-statistic__number) {
  font-size: 24px;
  font-weight: 700;
  line-height: 1.2;
  font-variant-numeric: tabular-nums;
  color: var(--el-text-color-primary);
}
.tile:hover { border-color: var(--el-color-primary-light-5); }
.tile.hot {
  --el-card-bg-color: color-mix(in srgb, var(--el-color-danger) 6%, var(--el-bg-color));
  border-color: color-mix(in srgb, var(--el-color-danger) 26%, transparent);
}
.tile.hot :deep(.el-statistic__number) { color: var(--el-color-danger); }
.tile-hint { margin-top: 4px; font-size: 12px; color: var(--el-text-color-secondary); }

.cards {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(160px, 1fr));
  gap: 14px;
  margin-bottom: 18px;
}
/* 常用入口：自适应网格，每张卡只做跳转 */
.quick {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(230px, 1fr));
  gap: 12px;
}
.quick-card {
  display: flex;
  align-items: center;
  gap: 12px;
  min-width: 0;
  padding: 14px 16px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-blank);
  text-decoration: none;
  color: inherit;
  transition: border-color 0.15s ease, background 0.15s ease;
}
.quick-card:hover {
  border-color: var(--el-color-primary-light-5);
  background: var(--el-fill-color-light);
}
.qc-icon {
  flex: none;
  width: 34px;
  height: 34px;
  border-radius: 8px;
  font-size: 18px;
  color: var(--el-color-primary);
  background: var(--el-color-primary-light-9);
}
.qc-body { flex: 1; min-width: 0; }
.qc-t { font-weight: 650; }
.qc-desc { margin-top: 2px; font-size: 12px; color: var(--el-text-color-secondary); }
.qc-arrow { flex: none; font-size: 14px; color: var(--el-text-color-secondary); }
/* 事件与运行信息：事件为主，信息卡在右 */
.cols {
  display: grid;
  grid-template-columns: minmax(0, 2fr) minmax(0, 1fr);
  gap: 16px;
  align-items: start;
}
.cols .panel { margin-bottom: 0; }
@media (max-width: 1100px) {
  .cols { grid-template-columns: minmax(0, 1fr); }
  .cols .panel { margin-bottom: 16px; }
}
.stat-link { display: block; min-width: 0; text-decoration: none; color: inherit; }
.stat {
  position: relative;
  height: 100%;
  overflow: hidden;
  transition: transform 0.18s ease, box-shadow 0.18s ease;
}
.stat :deep(.el-card__body) { padding: 18px 18px 16px; }
.stat::before {
  content: "";
  position: absolute;
  left: 0;
  top: 0;
  width: 30px;
  height: 3px;
  border-radius: 0 0 4px 0;
  background: var(--el-color-primary);
  opacity: 0.85;
  z-index: 1;
}
.stat:hover {
  transform: translateY(-1px);
  box-shadow: 0 2px 4px rgba(15, 23, 42, 0.05), 0 20px 44px -26px rgba(15, 23, 42, 0.4);
}
.stat :deep(.el-statistic__number) {
  font-size: 28px;
  font-weight: 700;
  line-height: 1.15;
  letter-spacing: -0.02em;
  font-variant-numeric: tabular-nums;
  color: var(--el-text-color-primary);
}
.stat :deep(.el-statistic__head) {
  margin-top: 6px;
  font-size: 12px;
  color: var(--el-text-color-secondary);
}
.evt {
  display: flex;
  align-items: baseline;
  gap: 8px;
  padding: 5px 2px;
  border-bottom: 1px dashed var(--el-border-color-lighter);
  font-size: 12.5px;
}
.evt-time { color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums; }
.evt-text { word-break: break-all; }
.evt-empty { padding: 14px 2px; }
</style>

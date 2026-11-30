<template>
  <div v-if="!t" class="panel">
    <el-skeleton :rows="4" animated />
  </div>
  <div v-else>
    <div class="back">
      <el-button link @click="$router.push('/tasks')">← 任务列表</el-button>
    </div>

    <div class="panel">
      <div class="panel-head">
        <h2>任务 #{{ t.id }}</h2>
        <el-tag :type="taskKindType(t.kind)" size="small">{{ taskKindText(t.kind) }}</el-tag>
        <el-tag :type="statusType(t.status, t.phase)" size="small">{{ statusText(t.status, t.phase) }}</el-tag>
        <span class="spacer" />
        <el-button v-if="canRetry(t.status, t.kind)" type="primary" @click="retry">重试</el-button>
        <el-button v-if="canCancel(t.status, t.kind)" @click="cancel">取消</el-button>
        <el-button v-if="canExtend" @click="extend">延长截止</el-button>
        <el-button v-if="canCheck" @click="check('verify')">校验设备</el-button>
        <el-button v-if="canCheck" @click="check('force')">强制重发</el-button>
        <el-button v-if="t.kind === 'relay'" @click="$router.push('/relay-list')">中继下发</el-button>
        <el-button v-if="t.kind === 'deploy'" @click="$router.push('/deploy')">部署作业</el-button>
        <el-button @click="$router.push('/tasks')">返回列表</el-button>
      </div>

      <div class="file-line">
        <b>{{ taskContent(t) }}</b>
        <span v-if="isFileLike" class="muted">{{ bytes(fileSize) }}</span>
        <span v-if="t.kind === 'deploy' && (t.payload || {}).pkg" class="muted mono">{{ (t.payload || {}).pkg }}</span>
        <template v-if="(t.payload || {}).sha">
          <code class="mono">{{ (t.payload || {}).sha }}</code>
          <el-button link type="primary" @click="copyText((t.payload || {}).sha, '哈希已复制')">复制哈希</el-button>
        </template>
      </div>

      <template v-if="isFileLike">
        <el-progress :percentage="pct" :stroke-width="10" :status="progressStatus" />
        <div class="stats muted">{{ bytes(sent) }} / {{ bytes(fileSize) }} · {{ pct }}%</div>
      </template>
      <div v-else-if="step" class="stats muted">当前步骤：{{ step }}</div>
    </div>

    <div class="grid-2">
      <div class="panel">
        <div class="panel-head"><h2>目标与参数</h2></div>
        <el-descriptions :column="1" size="small" border>
          <el-descriptions-item :label="t.kind === 'deploy' ? '主机' : '设备'">{{ t.target || '—' }}</el-descriptions-item>
          <el-descriptions-item label="类型">{{ taskKindText(t.kind) }}</el-descriptions-item>
          <el-descriptions-item v-if="t.kind === 'file'" label="目标路径">{{ (t.payload || {}).dir || '—' }}</el-descriptions-item>
          <el-descriptions-item v-if="t.kind === 'ota'" label="目标版本">{{ (t.payload || {}).version || '—' }}</el-descriptions-item>
          <el-descriptions-item v-if="t.kind === 'deploy'" label="组件">{{ (t.payload || {}).component || '—' }}</el-descriptions-item>
          <el-descriptions-item v-if="t.kind === 'deploy'" label="版本">{{ (t.payload || {}).version || '—' }}</el-descriptions-item>
          <el-descriptions-item v-if="t.kind === 'deploy'" label="架构">{{ (t.payload || {}).arch || '—' }}</el-descriptions-item>
          <el-descriptions-item label="重试">{{ t.attempt }} / {{ t.max_attempts }}</el-descriptions-item>
          <el-descriptions-item label="批次">{{ t.batch_id || '—' }}</el-descriptions-item>
        </el-descriptions>
      </div>
      <div class="panel">
        <div class="panel-head"><h2>时间与操作</h2></div>
        <el-descriptions :column="1" size="small" border>
          <el-descriptions-item label="创建时间">{{ time(t.created_ms) }}</el-descriptions-item>
          <el-descriptions-item label="开始时间">{{ time(t.started_ms) }}</el-descriptions-item>
          <el-descriptions-item label="截止时间">{{ time(t.deadline_ms) }}</el-descriptions-item>
          <el-descriptions-item label="结束时间">{{ time(t.finished_ms) }}</el-descriptions-item>
          <el-descriptions-item label="操作人">{{ t.actor || '—' }}</el-descriptions-item>
        </el-descriptions>
      </div>
    </div>

    <el-alert v-if="t.error" type="error" :title="'错误：' + t.error" :closable="false" show-icon />

    <div class="panel">
      <div class="panel-head">
        <h2>事件</h2>
        <span class="muted">部署作业的日志、OTA 的阶段历史都在这里</span>
      </div>
      <el-timeline v-if="events.length">
        <el-timeline-item v-for="(e, i) in events" :key="i" :timestamp="time(e.ts_ms)"
                          :type="e.level === 'error' ? 'danger' : (e.level === 'warn' ? 'warning' : 'primary')">
          <div v-if="e.step" class="step">{{ e.step }}</div>
          <pre class="log">{{ e.message }}</pre>
        </el-timeline-item>
      </el-timeline>
      <el-empty v-else description="暂无事件" :image-size="60" />
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { useRoute } from 'vue-router'
import { Api } from '@/shared/api.js'
import { bytes, copyText, time } from '@/shared/utils.js'
import {
  askExtendDeadline, taskCanCancel as canCancel, taskCanRetry as canRetry,
  taskContent, taskIsFileLike, taskKindText, taskKindType, taskPercent,
  taskStatusText as statusText, taskStatusType as statusType,
} from '@/shared/tasks.js'

const route = useRoute()
const t = ref(null)
const events = ref([])

const isFileLike = computed(() => (t.value ? taskIsFileLike(t.value.kind) : false))
const fileSize = computed(() => Number(((t.value || {}).payload || {}).size) || 0)
const sent = computed(() => Number(((t.value || {}).progress || {}).sent) || 0)
const step = computed(() => ((t.value || {}).progress || {}).step || '')
const pct = computed(() => (t.value ? taskPercent(t.value) : 0))
const canExtend = computed(() => isFileLike.value && t.value.status === 'timeout' &&
  Number(((t.value || {}).progress || {}).extend || 0) === 0)
const canCheck = computed(() => isFileLike.value && t.value.status === 'conflict')
const progressStatus = computed(() => {
  if (!t.value) return ''
  if (t.value.status === 'success') return 'success'
  if (['failed', 'timeout', 'conflict', 'unsupported'].includes(t.value.status)) return 'exception'
  return ''
})

async function load(silent) {
  try {
    const r = await Api.get('/api/v1/tasks/' + route.params.id)
    t.value = r
    events.value = Array.isArray(r.events) ? r.events : []
  } catch (e) {
    if (!silent) ElMessage.error('加载失败：' + e.message)
  }
}

async function retry() {
  try {
    await Api.post('/api/v1/distributions/' + route.params.id + '/retry', {})
    ElMessage.success('已重试')
    await load(true)
  } catch (e) { ElMessage.error('重试失败：' + e.message) }
}

async function cancel() {
  try {
    await Api.post('/api/v1/distributions/' + route.params.id + '/cancel', {})
    ElMessage.success('已取消')
    await load(true)
  } catch (e) { ElMessage.error('取消失败：' + e.message) }
}

async function extend() {
  const deadline = await askExtendDeadline()
  if (!deadline) return
  try {
    await Api.post('/api/v1/distributions/' + route.params.id + '/extend', { deadline_at_ms: deadline })
    ElMessage.success('已延长')
    await load(true)
  } catch (e) { ElMessage.error('延长失败：' + e.message) }
}

async function check(api) {
  try {
    const r = await Api.post('/api/v1/distributions/' + route.params.id + '/' + api, {})
    ElMessage.success(r.same ? '设备文件一致，已标记成功' : '设备文件不一致，已重新排队')
    await load(true)
  } catch (e) { ElMessage.error('操作失败：' + e.message) }
}

let timer = null
onMounted(() => {
  load()
  timer = setInterval(() => { if (!document.hidden) load(true) }, 3000)
})
onBeforeUnmount(() => { if (timer) clearInterval(timer) })
watch(() => route.params.id, () => load())
</script>

<style scoped>
.back { margin-bottom: 10px; }
.file-line { display: flex; align-items: center; gap: 10px; margin-bottom: 12px; flex-wrap: wrap; }
.file-line code { font-size: 12px; color: var(--el-text-color-secondary); word-break: break-all; }
.stats { margin-top: 6px; }
.step { font-weight: 600; margin-bottom: 4px; }
.log {
  margin: 0; font-family: var(--el-font-family-mono, monospace); font-size: 12px;
  white-space: pre-wrap; word-break: break-all; color: var(--el-text-color-regular);
}
@media (max-width: 599px) {
  .panel-head { flex-wrap: wrap; gap: 8px; }
}
</style>

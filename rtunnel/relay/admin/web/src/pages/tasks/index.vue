<template>
  <div class="panel">
    <div class="panel-head">
      <h2>任务</h2>
      <span class="muted">共 {{ total }} 条</span>
      <span class="spacer" />
      <el-select v-model="kind" class="kind" placeholder="全部类型" @change="onKind">
        <el-option v-for="k in kinds" :key="k.value" :label="k.label" :value="k.value" />
      </el-select>
      <el-input v-model="q" placeholder="搜索目标 / 文件 / 组件" clearable class="search">
        <template #prefix><el-icon><Search /></el-icon></template>
      </el-input>
      <el-button :loading="loading" @click="load">刷新</el-button>
    </div>

    <div v-if="batch" class="batch">
      <el-tag closable @close="clearBatch">本批：{{ batch }}</el-tag>
    </div>

    <el-tabs v-model="tab" @tab-change="onTab">
      <el-tab-pane v-for="t in tabs" :key="t.key" :name="t.key">
        <template #label>{{ t.label }} <span class="cnt">{{ t.count }}</span></template>
      </el-tab-pane>
    </el-tabs>

    <el-table :data="items" v-loading="loading" @sort-change="onSort">
      <el-table-column v-if="!isPhone" prop="id" label="ID" width="70" sortable="custom" />
      <el-table-column prop="file_name" label="内容" min-width="150" sortable="custom">
        <template #default="{ row }">
          {{ taskContent(row) }}
          <div v-if="row.kind === 'ota'" class="muted">目标版本 {{ (row.payload || {}).version || '—' }}</div>
          <div v-if="isPhone" class="muted">{{ row.target }}</div>
        </template>
      </el-table-column>
      <el-table-column label="类型" width="86">
        <template #default="{ row }">
          <el-tag :type="taskKindType(row.kind)" size="small">{{ taskKindText(row.kind) }}</el-tag>
        </template>
      </el-table-column>
      <el-table-column v-if="!isPhone" prop="target" label="目标" min-width="110" sortable="custom" />
      <el-table-column v-if="!isPhone" label="目录 / 状态" min-width="150">
        <template #default="{ row }">{{ progressText(row) }}</template>
      </el-table-column>
      <el-table-column prop="status" label="状态" :min-width="isPhone ? 100 : 110" sortable="custom">
        <template #default="{ row }">
          <el-tag :type="statusType(row.status, row.phase)" size="small" :title="row.error || ''">
            {{ statusText(row.status, row.phase) }}
          </el-tag>
          <div v-if="isPhone" class="muted">{{ progressText(row) }}</div>
        </template>
      </el-table-column>
      <el-table-column v-if="!isPhone" label="重试" width="70">
        <template #default="{ row }">{{ row.attempt }} / {{ row.max_attempts }}</template>
      </el-table-column>
      <el-table-column v-if="!isPhone" prop="deadline_ms" label="截止" min-width="150" sortable="custom">
        <template #default="{ row }">{{ time(row.deadline_ms) }}</template>
      </el-table-column>
      <el-table-column :min-width="isPhone ? 92 : 210" label="操作">
        <template #default="{ row }">
          <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onAction(c, row)">
            <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
            <template #dropdown>
              <el-dropdown-menu>
                <el-dropdown-item command="detail">详情</el-dropdown-item>
                <el-dropdown-item v-if="canRetry(row.status, row.kind)" command="retry">重试</el-dropdown-item>
                <el-dropdown-item v-if="canCancel(row.status, row.kind, row.batch_id)" command="cancel">取消</el-dropdown-item>
                <el-dropdown-item v-if="canExtend(row)" command="extend">延长</el-dropdown-item>
                <el-dropdown-item v-if="canCheck(row)" command="verify">校验</el-dropdown-item>
                <el-dropdown-item v-if="canCheck(row)" command="force">强制重发</el-dropdown-item>
              </el-dropdown-menu>
            </template>
          </el-dropdown>
          <template v-else>
            <el-button link type="primary" @click="$router.push('/tasks/' + row.id)">详情</el-button>
            <el-button v-if="canRetry(row.status, row.kind)" size="small" @click="retry(row)">重试</el-button>
            <el-button v-if="canCancel(row.status, row.kind, row.batch_id)" size="small" @click="cancel(row)">取消</el-button>
            <el-button v-if="canExtend(row)" size="small" @click="extend(row)">延长</el-button>
            <el-button v-if="canCheck(row)" size="small" @click="check(row, 'verify')">校验</el-button>
            <el-button v-if="canCheck(row)" size="small" @click="check(row, 'force')">强制重发</el-button>
          </template>
        </template>
      </el-table-column>
      <template #empty>
        <el-empty :description="hasFilter ? '没有符合条件的任务' : '还没有任务'" :image-size="70">
          <el-button v-if="hasFilter" @click="clearFilters">清除筛选</el-button>
          <template v-else>
            <el-button @click="$router.push('/distribute')">分发文件</el-button>
            <el-button @click="$router.push('/ota')">升级 Agent</el-button>
          </template>
        </el-empty>
      </template>
    </el-table>

    <div class="foot">
      <el-pagination v-model:current-page="page" :page-size="per" :total="total"
                     layout="prev, pager, next, total" background @current-change="load" />
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { bytes, time } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import {
  askExtendDeadline, taskCanCancel as canCancel, taskCancelPath, taskCanRetry as canRetry,
  taskContent, taskIsFileLike, taskKindText, taskKindType,
  taskStatusText as statusText, taskStatusType as statusType,
} from '@/shared/tasks.js'

const route = useRoute()
const router = useRouter()
const { isPhone } = useBreakpoint()

const kind = ref('')
const tab = ref('all')
const q = ref('')
const page = ref(1)
const per = 20
const batch = ref(String(route.query.batch || ''))
// 排序与旧的分发页一致：snake_case 列名，交给服务端排序（只对当前页排序是错的）
const sort = ref('')
const dir = ref(-1)
const items = ref([])
const total = ref(0)
const loading = ref(false)

const kinds = [
  { value: '', label: '全部类型' },
  { value: 'file', label: '文件分发' },
  { value: 'ota', label: 'OTA' },
  { value: 'relay', label: '中继下发' },
  { value: 'deploy', label: '部署作业' },
]

const tabs = ref([
  { key: 'all', label: '全部', count: 0 },
  { key: 'active', label: '进行中', count: 0 },
  { key: 'done', label: '已完成', count: 0 },
  { key: 'failed_group', label: '失败', count: 0 },
  { key: 'conflict', label: '冲突', count: 0 },
])

// 只能对文件/OTA 行做重试与延长；中继按批次、部署按作业，回各自页面
function canExtend(row) {
  return taskIsFileLike(row.kind) && row.status === 'timeout' &&
    Number((row.progress || {}).extend || 0) === 0
}

function canCheck(row) {
  return taskIsFileLike(row.kind) && row.status === 'conflict'
}

function progressText(t) {
  const p = t.payload || {}
  const g = t.progress || {}
  if (t.kind === 'deploy') return g.step || '—'
  if (t.kind === 'relay') return t.batch_id ? '批次 ' + t.batch_id : '—'
  const size = Number(p.size) || 0
  const sent = Number(g.sent) || 0
  if (t.status !== 'running') return (p.dir || '—') + (size ? ' · ' + bytes(size) : '')
  const pct = size ? Math.min(100, Math.floor((sent * 100) / size)) : 0
  return bytes(sent) + ' / ' + bytes(size) + ' ' + pct + '%'
}

function query() {
  let url = '/api/v1/tasks?page=' + page.value + '&per_page=' + per
  if (kind.value) url += '&kind=' + encodeURIComponent(kind.value)
  if (tab.value !== 'all') url += '&status=' + tab.value
  if (q.value.trim()) url += '&q=' + encodeURIComponent(q.value.trim())
  if (batch.value) url += '&batch=' + encodeURIComponent(batch.value)
  if (sort.value) url += '&sort=' + encodeURIComponent(sort.value) + '&dir=' + dir.value
  return url
}

async function load(silent) {
  if (!silent) loading.value = true
  try {
    const [r, sum] = await Promise.all([
      Api.get(query()),
      Api.get('/api/v1/tasks/summary' + (kind.value ? '?kind=' + encodeURIComponent(kind.value) : '')).catch(() => ({})),
    ])
    items.value = r.items || []
    total.value = r.total || 0
    tabs.value = [
      { key: 'all', label: '全部', count: sum.all || 0 },
      { key: 'active', label: '进行中', count: sum.active || 0 },
      { key: 'done', label: '已完成', count: sum.done || 0 },
      { key: 'failed_group', label: '失败', count: sum.failed || 0 },
      { key: 'conflict', label: '冲突', count: sum.conflict || 0 },
    ]
  } catch (e) {
    if (!silent) ElMessage.error('加载失败：' + e.message)
  } finally {
    loading.value = false
  }
}

function onKind() {
  page.value = 1
  tab.value = 'all'
  load()
}

function onSort({ prop, order }) {
  if (!order || !prop) {
    sort.value = ''
    dir.value = -1
  } else {
    sort.value = prop
    dir.value = order === 'ascending' ? 1 : -1
  }
  page.value = 1
  load()
}

function onTab() {
  page.value = 1
  load()
}

function clearBatch() {
  batch.value = ''
  page.value = 1
  load()
}

// 空态要回答「为什么空」：有筛选就一键清掉，没筛选就给下一步能做什么
const hasFilter = computed(() => !!(kind.value || q.value.trim() || batch.value || tab.value !== 'all'))

function clearFilters() {
  kind.value = ''
  tab.value = 'all'
  batch.value = ''
  q.value = ''
  page.value = 1
  load()
}

let debounce = null
watch(q, () => {
  clearTimeout(debounce)
  debounce = setTimeout(() => { page.value = 1; load(true) }, 250)
})

async function retry(row) {
  try {
    await Api.post('/api/v1/distributions/' + row.id + '/retry', {})
    ElMessage.success('已重试')
    await load(true)
  } catch (e) { ElMessage.error('重试失败：' + e.message) }
}

async function cancel(row) {
  // 中继下发的取消粒度是批次：行只是批次里的一个目标，必须在确认框里说清楚
  if (row.kind === 'relay') {
    try {
      await ElMessageBox.confirm(
        '将取消整个下发批次 ' + (row.batch_id || '') + '（含其余未完成设备）？', '取消任务',
        { type: 'warning' })
    } catch (e) { return }
  }
  try {
    await Api.post(taskCancelPath(row), {})
    ElMessage.success(row.kind === 'relay' ? '已取消整个批次' : '已取消')
    await load(true)
  } catch (e) { ElMessage.error('取消失败：' + e.message) }
}

async function extend(row) {
  const deadline = await askExtendDeadline()
  if (!deadline) return
  try {
    await Api.post('/api/v1/distributions/' + row.id + '/extend', { deadline_at_ms: deadline })
    ElMessage.success('已延长')
    await load(true)
  } catch (e) { ElMessage.error('延长失败：' + e.message) }
}

async function check(row, api) {
  try {
    const r = await Api.post('/api/v1/distributions/' + row.id + '/' + api, {})
    ElMessage.success(r.same ? '设备文件一致，已标记成功' : '设备文件不一致，已重新排队')
    await load(true)
  } catch (e) { ElMessage.error('操作失败：' + e.message) }
}

function onAction(cmd, row) {
  if (cmd === 'detail') router.push('/tasks/' + row.id)
  else if (cmd === 'retry') retry(row)
  else if (cmd === 'cancel') cancel(row)
  else if (cmd === 'extend') extend(row)
  else if (cmd === 'verify' || cmd === 'force') check(row, cmd)
}

let timer = null
onMounted(() => {
  load()
  timer = setInterval(() => { if (!document.hidden) load(true) }, 2000)
})
onBeforeUnmount(() => { if (timer) clearInterval(timer) })
</script>

<style scoped>
.kind { width: 130px; }
.search { width: 220px; }
.batch { margin-bottom: 8px; }
.cnt {
  display: inline-block; min-width: 18px; padding: 0 6px; margin-left: 4px;
  border-radius: 9px; background: var(--el-fill-color);
  color: var(--el-text-color-secondary); font-size: 11px; line-height: 18px; text-align: center;
}
.foot { display: flex; justify-content: flex-end; margin-top: 12px; }
@media (max-width: 599px) {
  .search, .kind { width: 100%; }
  .panel-head { flex-wrap: wrap; }
}
</style>

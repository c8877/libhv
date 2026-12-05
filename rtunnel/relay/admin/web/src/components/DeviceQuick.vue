<template>
  <div class="devq">
    <div class="devq-filters">
      <el-input v-model="q" placeholder="搜索命名 / 设备 ID / IP" clearable class="devq-search"
                @keyup.enter="openAll">
        <template #prefix><el-icon><Search /></el-icon></template>
      </el-input>
      <el-radio-group v-model="status" size="small">
        <el-radio-button value="all">全部 {{ counts.total }}</el-radio-button>
        <el-radio-button value="online">在线 {{ counts.online }}</el-radio-button>
        <el-radio-button value="offline">离线 {{ counts.offline }}</el-radio-button>
      </el-radio-group>
    </div>

    <div v-if="error" class="devq-err">
      设备列表加载失败：{{ error }}
      <el-button link type="primary" size="small" @click="refresh">重试</el-button>
    </div>

    <el-skeleton v-else-if="running && !rows.length" :rows="3" animated class="devq-skeleton" />

    <div v-else-if="!rows.length" class="devq-empty muted">
      {{ q ? '没有匹配的设备' : (status === 'offline' ? '没有离线设备' : '还没有设备接入，用左边生成安装命令') }}
    </div>

    <div v-else class="devq-list">
      <router-link v-for="r in rows" :key="r.devid" class="dev-row"
                   :to="'/agents/' + encodeURIComponent(r.devid)">
        <span class="dot" :class="{ on: r.online }" />
        <span class="nm">{{ r.name || r.devid }}</span>
        <span class="id mono">{{ r.devid }}</span>
        <span class="meta">{{ r.online ? (r.version || '在线') : ago(r.last_seen_ms) }}</span>
      </router-link>
    </div>

    <div class="devq-foot">
      <span class="muted">{{ q || status !== 'all' ? '按当前条件查看完整列表' : '设备、终端、串口都在设备页' }}</span>
      <span class="spacer" />
      <el-button link type="primary" size="small" @click="openAll">查看全部 →</el-button>
    </div>
  </div>
</template>

<script setup>
// 仪表盘「找设备」：输入即查，点行直接进详情；完整列表仍由设备页负责。
import { onBeforeUnmount, reactive, ref, watch } from 'vue'
import { useRouter } from 'vue-router'
import { Api } from '@/shared/api.js'
import { usePolling } from '@/shared/usePolling.js'

const router = useRouter()
const q = ref('')
const status = ref('all')
const rows = ref([])
const counts = reactive({ total: 0, online: 0, offline: 0 })

async function load() {
  const qs = new URLSearchParams({ page: '1', per_page: '5', status: status.value })
  if (q.value.trim()) qs.set('q', q.value.trim())
  const r = await Api.get('/api/v1/agents?' + qs.toString())
  rows.value = r.items || []
  counts.online = r.online || 0
  counts.offline = r.offline || 0
  counts.total = counts.online + counts.offline
}

const { running, error, refresh } = usePolling(load, { interval: 15000, backoffMax: 60000 })

let debounce = null
watch([q, status], () => {
  clearTimeout(debounce)
  debounce = setTimeout(refresh, 300)
})
onBeforeUnmount(() => clearTimeout(debounce))

function openAll() {
  const qs = new URLSearchParams()
  if (q.value.trim()) qs.set('q', q.value.trim())
  if (status.value !== 'all') qs.set('status', status.value)
  router.push('/agents' + (qs.toString() ? '?' + qs.toString() : ''))
}

function ago(ms) {
  if (!ms) return '从未上线'
  const s = Math.max(0, (Date.now() - ms) / 1000)
  if (s < 60) return '刚刚'
  if (s < 3600) return Math.floor(s / 60) + ' 分钟前'
  if (s < 86400) return Math.floor(s / 3600) + ' 小时前'
  return Math.floor(s / 86400) + ' 天前'
}
</script>

<style scoped>
.devq-filters { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; margin-bottom: 12px; }
.devq-search { flex: 1 1 220px; min-width: 180px; }
.devq-err { padding: 8px 2px; font-size: 13px; color: var(--el-color-danger); }
.devq-skeleton { padding: 6px 0; }
.devq-empty { padding: 12px 2px; font-size: 13px; }
.devq-list { display: flex; flex-direction: column; gap: 2px; }
.dev-row {
  display: flex;
  align-items: center;
  gap: 8px;
  padding: 7px 8px;
  border-radius: 8px;
  text-decoration: none;
  color: inherit;
}
.dev-row:hover { background: var(--el-fill-color-light); }
.dot {
  flex: 0 0 auto;
  width: 7px;
  height: 7px;
  border-radius: 50%;
  background: var(--el-text-color-placeholder);
}
.dot.on { background: var(--el-color-success); box-shadow: 0 0 0 3px color-mix(in srgb, var(--el-color-success) 18%, transparent); }
.nm {
  flex: 0 1 auto;
  max-width: 42%;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
  color: var(--el-text-color-primary);
}
.id {
  flex: 1 1 auto;
  min-width: 0;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
  font-size: 12px;
  color: var(--el-text-color-secondary);
  text-align: left;
}
.meta { flex: 0 0 auto; font-size: 12px; color: var(--el-text-color-secondary); }
.devq-foot {
  display: flex;
  align-items: center;
  gap: 10px;
  margin-top: 10px;
  padding-top: 10px;
  border-top: 1px dashed var(--el-border-color-lighter);
  font-size: 12px;
}
@media (max-width: 768px) {
  .id { display: none; }
  .nm { max-width: 60%; }
}
</style>

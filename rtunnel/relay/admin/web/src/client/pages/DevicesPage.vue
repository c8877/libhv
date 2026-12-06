<template>
  <div class="page-stack">
    <div class="panel">
      <div class="panel-head devices-head">
        <div class="head-main">
          <h2>设备</h2>
          <span class="muted">relay 上报的在线设备 + 本机 client.db 收藏</span>
        </div>
        <span class="spacer" />
        <el-input
          v-model="q"
          class="dev-search"
          placeholder="搜设备 ID / 型号 / IP / 备注"
          clearable
          :prefix-icon="Search"
        />
        <el-segmented v-model="scope" :options="scopes" size="small" />
        <el-button :icon="Refresh" :loading="refreshing" @click="refresh">刷新</el-button>
      </div>

      <div class="dev-meta muted">
        <span>{{ rows.length }} / {{ items.length }} 台</span>
        <span v-if="data && data.total">relay 可见 {{ data.total }} 台</span>
        <span v-if="data && data.loading && !items.length">正在拉取设备列表…</span>
        <span v-else-if="updatedText">更新于 {{ updatedText }}</span>
        <span v-if="!online">relay 未连接，只显示本机收藏</span>
      </div>

      <el-alert
        v-if="data && data.error"
        class="last-error"
        type="warning"
        :closable="false"
        show-icon
        :title="'设备列表：' + data.error"
      />

      <el-table
        v-loading="loading && !data"
        :data="rows"
        size="small"
        class="w-full dev-table"
        row-key="devid"
        @row-click="open"
      >
        <el-table-column label="状态" :width="narrow ? 68 : 86">
          <template #default="{ row }">
            <span class="dot-wrap">
              <span class="dot" :class="row.online ? 'on' : 'off'" />
              <span>{{ row.online ? '在线' : '离线' }}</span>
            </span>
          </template>
        </el-table-column>
        <el-table-column label="设备" :min-width="narrow ? 120 : 190">
          <template #default="{ row }">
            <div class="dev-name">
              <span class="mono">{{ row.devid }}</span>
              <el-tag disable-transitions v-if="row.saved" size="small" effect="plain" class="tag-saved">已收藏</el-tag>
            </div>
            <div v-if="row.name" class="muted small">{{ row.name }}</div>
            <div v-if="narrow" class="muted small mono">
              {{ row.online ? (row.ip || '-') : (row.last_ip || '离线') }}
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="型号 / 架构" min-width="170">
          <template #default="{ row }">
            <div class="one-line" :title="row.board || row.machine || ''">{{ row.board || row.machine || '-' }}</div>
            <div v-if="row.board && row.machine" class="muted small mono one-line" :title="row.machine">{{ row.machine }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="地址" min-width="130">
          <template #default="{ row }">
            <span class="mono">{{ row.online ? (row.ip || row.last_ip || '-') : (row.last_ip || '-') }}</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="版本" width="110">
          <template #default="{ row }">
            <span class="mono">{{ row.version || '-' }}</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="能力" min-width="190">
          <template #default="{ row }">
            <div class="chips">
              <el-tag disable-transitions v-if="capsOf(row).ports.length" size="small" effect="plain">
                {{ capsOf(row).ports.length }} 端口
              </el-tag>
              <el-tag disable-transitions v-if="capsOf(row).shell" size="small" type="success" effect="plain">Shell</el-tag>
              <el-tag disable-transitions v-if="capsOf(row).tty.length" size="small" type="warning" effect="plain">串口</el-tag>
              <el-tag disable-transitions v-if="capsOf(row).file" size="small" type="info" effect="plain">文件</el-tag>
              <el-tag disable-transitions v-if="capsOf(row).local_web" size="small" type="primary" effect="plain">本地页</el-tag>
              <span v-if="!hasCaps(row)" class="muted small">-</span>
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="映射" width="72" align="center">
          <template #default="{ row }">
            <span :class="{ muted: !row.forward_count }">{{ row.forward_count || 0 }}</span>
          </template>
        </el-table-column>
        <el-table-column label="操作" :width="narrow ? 140 : 150" align="right">
          <template #default="{ row }">
            <el-button link type="primary" @click.stop="open(row)">进入</el-button>
            <el-button v-if="!row.saved" link @click.stop="save(row)">收藏</el-button>
            <el-button v-else link type="danger" @click.stop="unsave(row)">取消收藏</el-button>
          </template>
        </el-table-column>
        <template #empty>
          <div class="empty-box">
            <div>{{ emptyText }}</div>
            <el-button v-if="!online" class="empty-act" type="primary" plain @click="$emit('settings')">去设置连接</el-button>
          </div>
        </template>
      </el-table>
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Refresh, Search } from '@element-plus/icons-vue'
import { api } from '../api.js'

const props = defineProps({
  status: { type: Object, default: null },
})
const emit = defineEmits(['open', 'settings'])

const data = ref(null)
const q = ref('')
const scope = ref('all')
const loading = ref(false)
const refreshing = ref(false)
const narrow = ref(false)
const scopes = [
  { label: '全部', value: 'all' },
  { label: '在线', value: 'online' },
  { label: '已收藏', value: 'saved' },
]

const online = computed(() => !!(props.status && props.status.online))
const items = computed(() => (data.value && data.value.items) || [])

const rows = computed(() => {
  const key = q.value.trim().toLowerCase()
  return items.value
    .filter((d) => {
      if (scope.value === 'online' && !d.online) return false
      if (scope.value === 'saved' && !d.saved) return false
      if (!key) return true
      return [d.devid, d.name, d.note, d.board, d.machine, d.ip, d.last_ip, d.version]
        .filter(Boolean)
        .some((v) => String(v).toLowerCase().includes(key))
    })
    .sort((a, b) => (b.online - a.online) || String(a.devid).localeCompare(String(b.devid)))
})

const emptyText = computed(() => {
  if (q.value.trim()) return '没有匹配的设备'
  if (!online.value) return 'relay 未连接，也没有收藏的设备'
  if (scope.value === 'saved') return '还没有收藏设备；在列表里点“收藏”即可离线留存'
  return 'relay 没有返回可见设备：确认接入账号的权限组是否包含设备'
})

const updatedText = computed(() => {
  if (!data.value || !data.value.age_ms) return ''
  const s = Math.max(0, Math.round(data.value.age_ms / 1000))
  if (s < 5) return '刚刚'
  if (s < 60) return s + ' 秒前'
  return Math.round(s / 60) + ' 分钟前'
})

// 列表只展示「agent 支持且当前账号有权限」的能力，避免点了才发现被 ACL 拒绝。
function capsOf(row) {
  const c = row.caps || {}
  const a = row.acl || {}
  return {
    ports: (c.ports || []).filter((p) => portAllowed(a.ports, p)),
    tty: (c.tty || []).filter((t) => ttyAllowed(a.tty, t)),
    shell: !!(c.shell && a.shell),
    file: !!(c.file && Number(a.file) > 0),
    local_web: c.local_web,
  }
}

function hasCaps(row) {
  const c = capsOf(row)
  return !!(c.shell || c.ports.length || c.tty.length || c.file || c.local_web)
}

// 权限组的端口/串口写法："22,8080,9000-9100,*" / "/dev/ttyS*,/dev/ttyUSB0"
function portAllowed(spec, port) {
  if (!spec) return false
  for (const part of String(spec).split(',')) {
    const one = part.trim()
    if (!one) continue
    if (one === '*') return true
    const dash = one.indexOf('-')
    if (dash < 0) {
      if (Number(one) === Number(port)) return true
    } else {
      const lo = Number(one.slice(0, dash))
      const hi = Number(one.slice(dash + 1))
      if (lo <= port && port <= hi) return true
    }
  }
  return false
}

function ttyAllowed(spec, path) {
  if (!spec) return false
  for (const part of String(spec).split(',')) {
    const one = part.trim()
    if (!one) continue
    if (one.endsWith('*')) {
      if (path.startsWith(one.slice(0, -1))) return true
    } else if (one === path) {
      return true
    }
  }
  return false
}

function open(row) {
  emit('open', row.devid)
}

async function load() {
  loading.value = true
  try {
    data.value = await api('devices')
  } catch (e) {
    ElMessage.error(e.message || '读取设备失败')
  } finally {
    loading.value = false
  }
}

async function refresh() {
  refreshing.value = true
  try {
    await api('devices', { method: 'POST', body: { action: 'refresh' } })
    await load()
    ElMessage.success('已请求 relay 刷新')
  } catch (e) {
    ElMessage.error(e.message || '刷新失败')
  } finally {
    refreshing.value = false
  }
}

async function save(row) {
  try {
    await api('devices', { method: 'POST', body: { action: 'save', devid: row.devid } })
    ElMessage.success('已收藏到 client.db')
    await load()
  } catch (e) {
    ElMessage.error(e.message || '收藏失败')
  }
}

async function unsave(row) {
  try {
    await ElMessageBox.confirm('从 client.db 移除设备 ' + row.devid + ' 的收藏与参数？', '取消收藏', {
      type: 'warning', confirmButtonText: '移除', cancelButtonText: '取消',
    })
  } catch (e) {
    return
  }
  try {
    await api('devices', { method: 'POST', body: { action: 'delete', devid: row.devid } })
    ElMessage.success('已移除')
    await load()
  } catch (e) {
    ElMessage.error(e.message || '移除失败')
  }
}

let timer = null
function onResize() {
  narrow.value = window.innerWidth <= 760
}
onMounted(() => {
  onResize()
  window.addEventListener('resize', onResize)
  load()
  timer = setInterval(() => {
    if (!document.hidden) load()
  }, 3000)
})
onBeforeUnmount(() => {
  if (timer) clearInterval(timer)
  window.removeEventListener('resize', onResize)
})
</script>

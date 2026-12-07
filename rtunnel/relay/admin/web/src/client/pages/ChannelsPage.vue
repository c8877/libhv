<template>
  <div class="page-stack">
    <div class="panel">
      <div class="panel-head">
        <h2>通道</h2>
        <span class="muted">本机端点 ↔ 设备资源，一条通道就是一个流</span>
        <span class="spacer" />
        <el-button type="primary" :icon="Plus" @click="openCreate">建立通道</el-button>
      </div>

      <el-table :data="portChannels" class="w-full chan-table" size="small">
        <el-table-column label="资源" :min-width="narrow ? 150 : 210">
          <template #default="{ row }">
            <div class="chan-res">
              <el-tag disable-transitions size="small" type="success" effect="plain">端口</el-tag>
              <span class="mono">TCP {{ row.resource }}</span>
              <el-tag v-if="narrow" disable-transitions size="small"
                :type="row.state === 'listening' ? 'success' : 'info'" effect="plain">
                {{ row.state === 'listening' ? '监听中' : row.state }}
              </el-tag>
            </div>
            <div class="muted small">
              <el-button link type="primary" @click="$emit('open', row.devid)">{{ row.devid }}</el-button>
              <span v-if="nameOf(row.devid)"> · {{ nameOf(row.devid) }}</span>
            </div>
            <div v-if="narrow" class="chan-endpoint">
              <span class="mono one-line" :title="row.local">{{ row.local }}</span>
              <el-button link type="primary" :icon="CopyDocument" @click="copy(row.local, '端点')" />
              <el-button link type="primary" :icon="TopRight" @click="openUrl(row)" />
            </div>
          </template>
        </el-table-column>

        <el-table-column v-if="!narrow" label="本机端点" min-width="200">
          <template #default="{ row }">
            <div class="chan-local">
              <span class="mono one-line" :title="row.local">{{ row.local }}</span>
              <el-button link type="primary" :icon="CopyDocument" title="复制" @click="copy(row.local, '端点')" />
              <el-button link type="primary" :icon="TopRight" title="在浏览器打开" @click="openUrl(row)" />
            </div>
          </template>
        </el-table-column>

        <el-table-column v-if="!narrow" label="状态" width="150">
          <template #default="{ row }">
            <el-tag disable-transitions size="small" :type="row.state === 'listening' ? 'success' : 'info'" effect="plain">
              {{ row.state === 'listening' ? '监听中' : row.state }}
            </el-tag>
            <span class="muted small chan-active">{{ row.active || 0 }} 连接</span>
          </template>
        </el-table-column>

        <el-table-column v-if="!narrow" label="流量" width="140">
          <template #default="{ row }">
            <span class="muted small">↓ {{ bytes(row.down) }} · ↑ {{ bytes(row.up) }}</span>
          </template>
        </el-table-column>

        <el-table-column v-if="!narrow" label="存活" width="100">
          <template #default="{ row }">{{ ago(row.since_ms) }}</template>
        </el-table-column>

        <el-table-column label="操作" :width="narrow ? 72 : 100" align="right">
          <template #default="{ row }">
            <el-button size="small" link type="danger" @click="closeChannel(row)">关闭</el-button>
          </template>
        </el-table-column>

        <template #empty>
          <div class="empty-box">
            <div class="empty-title">还没有通道</div>
            <div class="muted">选择设备 → 选择资源 → 指定本机端点，三步建立。</div>
            <el-button class="empty-act" type="primary" plain @click="openCreate">建立第一条通道</el-button>
          </div>
        </template>
      </el-table>

      <el-alert
        v-if="last"
        class="last-created"
        type="success"
        :closable="true"
        show-icon
        @close="last = null"
      >
        <template #title>
          通道已建立：<span class="mono">{{ last.local }}</span> → {{ last.devid }} TCP {{ last.resource }}
          <el-button link type="primary" @click="copy(last.local, '端点')">复制</el-button>
          <el-button link type="primary" @click="openUrl(last)">打开</el-button>
        </template>
      </el-alert>

      <div class="muted hint">
        端口通道监听在 <span class="mono">127.0.0.1</span>，只有本机能连。目标端口必须同时出现在 agent 的
        <span class="mono">--allow</span> 和你的权限组里。设备本地页也能用这种方式暴露：把目标端口设为
        agent 本地页端口（通常是 8080）。
      </div>
    </div>

    <div class="panel">
      <div class="panel-head">
        <h2>整机网络</h2>
        <span class="muted">SOCKS5 动态端口，一次覆盖任意设备的任意端口</span>
      </div>
      <div v-if="!netChannels.length" class="empty-box net-empty">
        <div class="empty-title">SOCKS5 未开启</div>
        <div class="muted">需要“整台设备的任意端口”时用它；只开一条固定端口用上面的端口通道更省心。</div>
        <el-button class="empty-act" plain @click="$emit('settings')">到设置里开启</el-button>
      </div>
      <el-table v-else :data="netChannels" class="w-full" size="small">
        <el-table-column label="本机端点" min-width="180">
          <template #default="{ row }">
            <span class="mono">{{ row.local }}</span>
            <el-button link type="primary" :icon="CopyDocument" @click="copy(row.local, 'SOCKS5 端点')" />
          </template>
        </el-table-column>
        <el-table-column label="用法" min-width="260">
          <template #default>
            <span class="muted small mono">
              curl --socks5-hostname {{ (netChannels[0] && netChannels[0].local) || '127.0.0.1:1080' }} http://&lt;devid&gt;:&lt;port&gt;/
            </span>
          </template>
        </el-table-column>
        <el-table-column label="状态" width="110">
          <template #default><el-tag disable-transitions size="small" type="success" effect="plain">监听中</el-tag></template>
        </el-table-column>
        <el-table-column label="操作" width="100" align="right">
          <template #default>
            <el-button size="small" link type="primary" @click="$emit('settings')">去设置</el-button>
          </template>
        </el-table-column>
      </el-table>
    </div>

    <TtyManager :status="status" :devices="devices" @reload="$emit('reload')" @opened="loadDevices" />

    <div v-if="children.length" class="panel">
      <div class="panel-head"><h2>按需 agent</h2><span class="muted">--allow-shell 拉起的临时进程</span></div>
      <el-table :data="children" class="w-full" size="small">
        <el-table-column prop="devid" label="设备" min-width="180" />
        <el-table-column prop="pid" label="PID" width="110" />
        <el-table-column label="操作" width="100" align="right">
          <template #default="{ row }">
            <el-button size="small" link type="danger" @click="stopChild(row)">停止</el-button>
          </template>
        </el-table-column>
      </el-table>
    </div>

    <el-dialog v-model="dialog" title="建立通道" :width="narrow ? '94%' : '560px'" destroy-on-close>
      <el-form ref="formRef" :model="form" :rules="rules" label-position="top" @submit.prevent>
        <el-form-item label="设备" prop="devid">
          <el-select
            v-model="form.devid"
            class="w-full"
            filterable
            placeholder="选择在线设备"
            @change="onDeviceChange"
          >
            <el-option v-for="d in onlineDevices" :key="d.devid" :value="d.devid" :label="labelOf(d)" />
          </el-select>
        </el-form-item>

        <el-form-item label="资源（设备端口）" prop="target">
          <el-select
            v-model="form.target"
            class="w-full"
            filterable
            allow-create
            default-first-option
            placeholder="从设备能力里选，或直接填端口"
          >
            <el-option
              v-for="p in portOptions"
              :key="p.port"
              :value="p.port"
              :label="p.label"
            />
          </el-select>
          <div class="muted small form-tip">
            <template v-if="!form.devid">先选设备，端口列表来自 agent 上报的能力和你的权限组。</template>
            <template v-else-if="!portOptions.length">这台设备没有可用的端口能力（agent --allow 为空或权限组不允许）。</template>
            <template v-else>只列当前账号有权访问的端口。</template>
          </div>
        </el-form-item>

        <el-form-item label="本机端点" required>
          <div class="endpoint-row">
            <el-input v-model="form.host" class="mono grow" placeholder="127.0.0.1" />
            <span class="muted">:</span>
            <el-input-number v-model="form.localPort" class="w120" :min="1" :max="65535" :controls="false" />
          </div>
          <div class="muted small form-tip">默认只监听本机；改成 0.0.0.0 会让同网段其他机器也能连进来。</div>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="dialog = false">取消</el-button>
        <el-button type="primary" :loading="saving" @click="create">建立</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { CopyDocument, Plus, TopRight } from '@element-plus/icons-vue'
import { api } from '../api.js'
import { capsOf } from '../perm.js'
import TtyManager from '../components/TtyManager.vue'

const props = defineProps({
  status: { type: Object, default: null },
})
const emit = defineEmits(['reload', 'open', 'settings'])

const formRef = ref(null)
const dialog = ref(false)
const saving = ref(false)
const narrow = ref(false)
const devices = ref([])
const last = ref(null)

const form = reactive({ devid: '', target: 0, host: '127.0.0.1', localPort: 16000 })

const channels = computed(() => (props.status && props.status.channels) || [])
const portChannels = computed(() => channels.value.filter((c) => c.kind === 'port'))
const netChannels = computed(() => channels.value.filter((c) => c.kind === 'net'))
const children = computed(() => (props.status && props.status.children) || [])
const onlineDevices = computed(() => devices.value.filter((d) => d.online))
const selected = computed(() => devices.value.find((d) => d.devid === form.devid) || null)

// 资源列表 = agent 上报的端口 ∩ 权限组允许的端口；本地页单独标出来
const portOptions = computed(() => {
  const d = selected.value
  if (!d) return []
  const caps = capsOf(d)
  const out = caps.ports.map((p) => ({ port: p, label: '端口 ' + p }))
  const web = (d.caps && d.caps.local_web) || ''
  const m = /:(\d+)$/.exec(web)
  if (m) {
    const p = Number(m[1])
    if (caps.ports.includes(p) && !out.some((x) => x.port === p)) {
      out.unshift({ port: p, label: '设备本地页（' + web + '）' })
    } else if (caps.ports.includes(p) && out.some((x) => x.port === p)) {
      out[out.findIndex((x) => x.port === p)].label = '设备本地页（' + web + '）'
    }
  }
  return out
})

const rules = {
  devid: [{ required: true, message: '请选择设备', trigger: 'change' }],
  target: [{ required: true, message: '请选择或填写端口', trigger: 'change' }],
}

function labelOf(d) {
  return d.name ? d.devid + ' · ' + d.name : d.devid
}

function nameOf(devid) {
  const d = devices.value.find((x) => x.devid === devid)
  return d ? d.name : ''
}

function text(v) {
  return v === undefined || v === null || v === '' ? '-' : String(v)
}

function bytes(n) {
  const v = Number(n) || 0
  if (v < 1024) return v + ' B'
  if (v < 1024 * 1024) return (v / 1024).toFixed(1) + ' KB'
  if (v < 1073741824) return (v / 1048576).toFixed(1) + ' MB'
  return (v / 1073741824).toFixed(2) + ' GB'
}

function ago(ms) {
  const t = Number(ms) || 0
  if (!t) return '-'
  const s = Math.max(0, Math.floor((Date.now() - t) / 1000))
  if (s < 60) return s + ' 秒'
  if (s < 3600) return Math.floor(s / 60) + ' 分钟'
  if (s < 86400) return Math.floor(s / 3600) + ' 小时'
  return Math.floor(s / 86400) + ' 天'
}

function usedPorts() {
  const used = new Set()
  for (const c of channels.value) {
    if (c.kind === 'port' && c.listen_port) used.add(Number(c.listen_port))
  }
  const socks = (props.status && props.status.socks) || {}
  if (socks.enabled && socks.port) used.add(Number(socks.port))
  return used
}

// 本地端口只避开「本进程已经用的」；机器上别的程序占了只能等建立时报错。
// 从随机位置起扫，避免每次都撞同一个被占的端口。
function suggestPort() {
  const used = usedPorts()
  const start = 16000 + Math.floor(Math.random() * 900)
  for (let i = 0; i < 900; ++i) {
    const p = start + i
    if (p <= 65535 && !used.has(p)) return p
  }
  return 16000
}

async function loadDevices() {
  try {
    const r = await api('devices')
    devices.value = r.items || []
  } catch (e) {
    devices.value = []
  }
}

async function openCreate() {
  await loadDevices()
  if (!devices.value.some((d) => d.devid === form.devid && d.online)) {
    form.devid = onlineDevices.value.length ? onlineDevices.value[0].devid : ''
  }
  form.host = '127.0.0.1'
  form.localPort = suggestPort()
  form.target = 0
  onDeviceChange()
  dialog.value = true
}

function onDeviceChange() {
  const list = portOptions.value
  if (list.length && !list.some((x) => x.port === Number(form.target))) form.target = list[0].port
}

// 设备列表是异步拉的：设备/能力晚到一步时把默认端口补上，避免用户点「建立」才发现没选资源
watch([selected, portOptions], () => {
  const list = portOptions.value
  if (!list.length) return
  if (!list.some((x) => x.port === Number(form.target))) form.target = list[0].port
})

async function create() {
  try {
    await formRef.value.validate()
  } catch (e) {
    return
  }
  const body = {
    listen: String(form.host).trim() + ':' + Number(form.localPort),
    devid: String(form.devid).trim(),
    port: Number(form.target),
  }
  saving.value = true
  try {
    const r = await api('forward', { method: 'POST', body })
    if (r && r.warning) ElMessage.warning(r.warning)
    else ElMessage.success('通道已建立')
    last.value = { local: body.listen, devid: body.devid, resource: body.port }
    dialog.value = false
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '建立失败')
  } finally {
    saving.value = false
  }
}

async function closeChannel(row) {
  try {
    await ElMessageBox.confirm(
      '关闭后本机端点 ' + row.local + ' 会立即停止监听，正在使用的连接会断开。',
      '关闭通道',
      { type: 'warning', confirmButtonText: '关闭', cancelButtonText: '取消' },
    )
  } catch (e) {
    return
  }
  try {
    await api('channel?action=close', { method: 'POST', body: { kind: row.kind, listen_port: row.listen_port } })
    ElMessage.success('通道已关闭')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '关闭失败')
  }
}

async function stopChild(row) {
  try {
    await api('child.stop', { method: 'POST', body: { devid: row.devid } })
    ElMessage.success('已停止')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '停止失败')
  }
}

async function copy(v, what) {
  try {
    await navigator.clipboard.writeText(String(v))
    ElMessage.success(what + '已复制')
  } catch (e) {
    ElMessage.warning('复制失败，请手动选择')
  }
}

function openUrl(row) {
  const host = String(row.local || '').split(':')[0] || '127.0.0.1'
  const port = Number(row.listen_port || String(row.local || '').split(':').pop())
  if (!port) return
  window.open('http://' + host + ':' + port + '/', '_blank', 'noopener')
}

function onResize() {
  narrow.value = window.innerWidth <= 760
}

onMounted(() => {
  onResize()
  window.addEventListener('resize', onResize)
  loadDevices()
})

onBeforeUnmount(() => window.removeEventListener('resize', onResize))
</script>

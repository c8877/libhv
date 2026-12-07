<template>
  <div class="page-stack">
    <div class="panel">
      <div class="panel-head">
        <h2>串口会话</h2>
        <span class="muted">{{ scopeHint }}</span>
      </div>
      <!-- 键盘与设备表一致：↑↓ 选行，回车复制本地链接 -->
      <div ref="ttyWrap" class="table-wrap" tabindex="0" role="region"
           aria-label="串口会话：上下方向键选择，回车复制本地链接"
           @keydown="onTtyTableKey">
      <el-table ref="ttyTable" :data="rows" class="tty-table" empty-text="还没有打开的串口"
                highlight-current-row row-class-name="row-click" @row-click="rememberRow">
        <el-table-column v-if="!devid" label="设备" :min-width="narrow ? 96 : 130">
          <template #default="{ row }">
            <el-button link type="primary" @click="$emit('open', row.devid)">{{ row.devid }}</el-button>
          </template>
        </el-table-column>
        <el-table-column label="串口" :min-width="narrow ? 150 : 200">
          <template #default="{ row }">
            <div class="tty-path">
              <span class="mono one-line" :title="row.path">{{ row.path }}</span>
              <el-tag disable-transitions size="small" :type="row.monitor ? 'info' : 'success'" effect="plain">
                {{ row.monitor ? '只读监听' : '读写' }}
              </el-tag>
            </div>
            <div v-if="narrow" class="muted small mono one-line" :title="row.link">{{ text(row.link) }}</div>
            <div class="muted small">{{ paramText(row) }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="本地链接" min-width="180">
          <template #default="{ row }">
            <span class="mono one-line" :title="row.link">{{ text(row.link) }}</span>
            <el-button v-if="row.link" link type="primary" :icon="CopyDocument" @click="copy(row.link, '链接')" />
          </template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="PTY" width="120">
          <template #default="{ row }"><span class="mono">{{ text(row.pts) }}</span></template>
        </el-table-column>
        <el-table-column v-if="!narrow" label="收发" width="118">
          <template #default="{ row }">
            <span class="muted small">↓ {{ bytes(row.down) }} · ↑ {{ bytes(row.up) }}</span>
          </template>
        </el-table-column>
        <el-table-column label="操作" :width="narrow ? 64 : 160" align="right">
          <template #default="{ row }">
            <el-button v-if="!narrow && !row.monitor" size="small" link type="primary" @click="monitor(row)">只读监听</el-button>
            <el-button size="small" link type="danger" @click="close(row)">关闭</el-button>
          </template>
        </el-table-column>
      </el-table>
      </div>
      <div class="muted hint">
        同一串口只能有一个读写会话；需要多人同时看时用「只读监听」，它只收数据、不能写。
        关闭会话会删除本地 PTY 链接。
      </div>
    </div>

    <div class="panel">
      <div class="panel-head">
        <h2>打开串口</h2>
        <span class="muted">设备的串口 → 本机 PTY 链接</span>
      </div>
      <el-form ref="formRef" :model="form" :rules="rules" label-position="top" class="add-form" @submit.prevent>
        <div class="form-row">
          <el-form-item v-if="!devid" label="设备" prop="devid" class="grow">
            <el-select
              v-model="form.devid"
              class="dev-pick"
              placeholder="选择在线设备，或直接输入设备 ID"
              filterable
              allow-create
              default-first-option
            >
              <el-option v-for="d in onlineDevices" :key="d.devid" :value="d.devid" :label="labelOf(d)" />
            </el-select>
          </el-form-item>
          <el-form-item label="设备串口" prop="path">
            <el-select
              v-model="form.path"
              class="mono w220"
              placeholder="/dev/ttyS0"
              filterable
              allow-create
              default-first-option
            >
              <el-option v-for="p in pathOptions" :key="p" :value="p" :label="p" />
            </el-select>
          </el-form-item>
          <el-form-item label="波特率" prop="baud">
            <el-input-number v-model="form.baud" class="w140" :min="300" :max="4000000" :step="100" />
          </el-form-item>
          <el-form-item label="数据位">
            <el-select v-model="form.dataBits" class="w90">
              <el-option :value="8" label="8" />
              <el-option :value="7" label="7" />
              <el-option :value="6" label="6" />
              <el-option :value="5" label="5" />
            </el-select>
          </el-form-item>
          <el-form-item label="校验">
            <el-select v-model="form.parity" class="w90">
              <el-option value="N" label="无" />
              <el-option value="E" label="偶" />
              <el-option value="O" label="奇" />
            </el-select>
          </el-form-item>
          <el-form-item label="停止位">
            <el-select v-model="form.stopBits" class="w90">
              <el-option :value="1" label="1" />
              <el-option :value="2" label="2" />
            </el-select>
          </el-form-item>
          <el-form-item label="本地链接" prop="link">
            <el-input v-model="form.link" class="mono w200" placeholder="/tmp/rtunnel-tty" @input="linkTouched = true" />
          </el-form-item>
          <el-form-item label="打开方式">
            <el-radio-group v-model="form.mode" @change="syncLink">
              <el-radio-button value="rw">读写</el-radio-button>
              <el-radio-button value="monitor">只读监听</el-radio-button>
              <el-radio-button value="takeover">强制接管</el-radio-button>
            </el-radio-group>
          </el-form-item>
          <el-form-item class="form-act">
            <el-button type="primary" :loading="saving" @click="openTty">打开</el-button>
          </el-form-item>
        </div>
      </el-form>
      <div class="muted hint">{{ modeHint }}</div>
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { CopyDocument } from '@element-plus/icons-vue'
import { api } from '../api.js'
import { capsOf } from '../perm.js'

const props = defineProps({
  status: { type: Object, default: null },
  // 设备详情页固定设备；串口页留空，由用户选择
  devid: { type: String, default: '' },
  device: { type: Object, default: null },
  devices: { type: Array, default: () => [] },
  prefill: { type: Object, default: null },
})
const emit = defineEmits(['reload', 'open', 'opened'])

const formRef = ref(null)
const saving = ref(false)
const narrow = ref(false)
const linkTouched = ref(false)
const form = reactive({
  devid: props.devid || '',
  path: '',
  baud: 115200,
  dataBits: 8,
  parity: 'N',
  stopBits: 1,
  link: '',
  mode: 'rw',
})

const onlineDevices = computed(() => props.devices.filter((d) => d.online))
const rows = computed(() => {
  const all = (props.status && props.status.ttys) || []
  return props.devid ? all.filter((t) => t.devid === props.devid) : all
})
const selected = computed(() => {
  if (props.devid) return props.device
  return props.devices.find((d) => d.devid === form.devid) || null
})
const pathOptions = computed(() => (selected.value ? capsOf(selected.value).tty : []))
const scopeHint = computed(() =>
  props.devid ? '这台设备上的串口会话' : '所有设备上已打开的串口')
const modeHint = computed(() => {
  if (form.mode === 'monitor') return '只读监听收不到写方向，适合多人同时看同一路串口；打开前需要已经有读写会话。'
  if (form.mode === 'takeover') return '强制接管会断开该串口上现有的读写会话（只读监听也会一起结束），然后独占打开。'
  return '工具里设置的波特率不会传到设备，实际参数以这里为准。关闭后重新打开会生成新的 PTY。'
})

function text(v) {
  return v === undefined || v === null || v === '' ? '-' : String(v)
}

function bytes(n) {
  const v = Number(n) || 0
  if (v < 1024) return v + ' B'
  if (v < 1024 * 1024) return (v / 1024).toFixed(1) + ' KB'
  return (v / 1024 / 1024).toFixed(1) + ' MB'
}

function paramText(t) {
  const par = t.parity === 1 ? 'E' : t.parity === 2 ? 'O' : 'N'
  return (t.baud || '-') + ' ' + (t.data_bits || 8) + par + (t.stop_bits || 1)
}

function labelOf(d) {
  return d.name ? d.devid + ' · ' + d.name : d.devid
}

// 链接默认按「设备 + 串口名 + 模式」生成，用户手改后就不再覆盖
function syncLink() {
  const dv = props.devid || form.devid
  const base = '/tmp/rtunnel-' + String(dv || 'dev').replace(/[^A-Za-z0-9._-]/g, '_') +
    '-' + String(form.path || 'tty').split('/').pop()
  form.link = linkTouched.value ? form.link : base + (form.mode === 'monitor' ? '-mon' : '')
}

watch(() => form.devid, () => {
  if (!props.devid) {
    const list = pathOptions.value
    if (!list.includes(form.path)) form.path = list[0] || ''
  }
  syncLink()
})

watch(pathOptions, (list) => {
  if (!form.path || !list.includes(form.path)) form.path = list[0] || form.path
  syncLink()
})

watch(() => props.prefill, (p) => {
  if (!p) return
  if (typeof p.tty_path === 'string' && p.tty_path) form.path = p.tty_path
  form.baud = Number(p.tty_baud) || form.baud
  form.dataBits = Number(p.tty_data_bits) || form.dataBits
  form.parity = p.tty_parity === 'E' || p.tty_parity === 'O' ? p.tty_parity : form.parity
  form.stopBits = Number(p.tty_stop_bits) === 2 ? 2 : form.stopBits
  if (typeof p.tty_link === 'string' && p.tty_link) {
    form.link = p.tty_link
    linkTouched.value = true
  }
}, { immediate: true })

const rules = {
  devid: [{ required: true, message: '请选择设备', trigger: 'change' },
    { pattern: /^[A-Za-z0-9._-]+$/, message: '只能包含字母、数字、点、下划线、短横线', trigger: 'blur' }],
  path: [{ required: true, message: '请选择或填写设备串口', trigger: 'blur' }],
  link: [{ required: true, message: '请填写本地链接', trigger: 'blur' }],
}

async function waitTty(devid, path, link, errBefore) {
  // OPEN 是异步的：轮询几轮确认流真的起来了，顺便把 relay/agent 的拒绝原因带回来
  for (let i = 0; i < 8; i++) {
    await new Promise((r) => setTimeout(r, 150))
    const st = await api('status')
    if ((st.ttys || []).some((t) => t.devid === devid && t.path === path && t.link === link)) return true
    if (st.tty_error_ms && st.tty_error_ms > errBefore && st.tty_error) throw new Error(st.tty_error)
  }
  return false
}

async function openTty() {
  try {
    await formRef.value.validate()
  } catch (e) {
    return
  }
  const dv = props.devid || String(form.devid).trim()
  const path = form.path.trim()
  const link = form.link.trim()
  const errBefore = (props.status && props.status.tty_error_ms) || 0
  saving.value = true
  try {
    await api('tty', {
      method: 'POST',
      body: {
        devid: dv,
        path,
        baud: form.baud,
        data_bits: form.dataBits,
        parity: form.parity,
        stop_bits: form.stopBits,
        link,
        monitor: form.mode === 'monitor',
        takeover: form.mode === 'takeover',
      },
    })
    if (!(await waitTty(dv, path, link, errBefore))) throw new Error('打开串口超时，请刷新后确认')
    ElMessage.success(form.mode === 'monitor' ? '只读监听已打开' : '串口已打开')
    emit('opened', {
      devid: dv,
      path,
      baud: form.baud,
      data_bits: form.dataBits,
      parity: form.parity,
      stop_bits: form.stopBits,
      link,
    })
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '打开串口失败')
    emit('reload')
  } finally {
    saving.value = false
  }
}

async function monitor(row) {
  linkTouched.value = false
  form.path = row.path
  form.baud = row.baud
  form.dataBits = row.data_bits
  form.parity = row.parity === 1 ? 'E' : row.parity === 2 ? 'O' : 'N'
  form.stopBits = row.stop_bits
  form.mode = 'monitor'
  syncLink()
  await openTty()
}

async function close(row) {
  try {
    await ElMessageBox.confirm(
      '关闭后本地 PTY 链接会被删除，正在读写的工具会断开。' + (row.monitor ? '' : '监听这条串口的只读会话也会一起关闭。'),
      '关闭串口会话',
      { type: 'warning', confirmButtonText: '关闭', cancelButtonText: '取消' })
  } catch (e) {
    return
  }
  try {
    await api('tty?action=close', { method: 'POST', body: { sid: row.sid } })
    ElMessage.success('串口会话已关闭')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '关闭失败')
  }
}

const ttyWrap = ref(null)
const ttyTable = ref(null)
let ttyCurIdx = 0

function rememberRow(row) {
  ttyCurIdx = rows.value.indexOf(row)
}

// 串口行没有“打开”动作，回车做最常用且无副作用的事：复制本地链接
function onTtyTableKey(e) {
  const list = rows.value
  if (!list.length) return
  const t = e.target
  if (t && t !== ttyWrap.value && t.closest && t.closest('button, a, input, textarea')) return
  if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    e.preventDefault()
    const step = e.key === 'ArrowDown' ? 1 : -1
    ttyCurIdx = Math.max(0, Math.min(list.length - 1, ttyCurIdx + step))
    if (ttyTable.value) ttyTable.value.setCurrentRow(list[ttyCurIdx])
    return
  }
  if (e.key === 'Enter') {
    const row = list[ttyCurIdx]
    if (!row) return
    e.preventDefault()
    if (row.link) copy(row.link, '链接')
  }
}

async function copy(v, what) {
  try {
    await navigator.clipboard.writeText(v)
    ElMessage.success('已复制' + what)
  } catch (e) {
    ElMessage.warning('复制失败，请手动复制：' + v)
  }
}

function onResize() {
  narrow.value = window.innerWidth <= 760
}

onMounted(() => {
  onResize()
  window.addEventListener('resize', onResize)
  if (!props.devid && onlineDevices.value.length) form.devid = onlineDevices.value[0].devid
  syncLink()
})

onBeforeUnmount(() => window.removeEventListener('resize', onResize))
</script>

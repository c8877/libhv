<template>
  <div class="page-stack">
    <div v-if="tty && tty.open" class="panel">
      <div class="panel-head">
        <h2>串口转发</h2>
        <el-tag disable-transitions type="success" size="small">已打开</el-tag>
      </div>
      <el-descriptions :column="2" size="small" border>
        <el-descriptions-item label="设备">
          <el-button link type="primary" @click="$emit('open', tty.devid)">{{ text(tty.devid) }}</el-button>
        </el-descriptions-item>
        <el-descriptions-item label="设备串口"><span class="mono">{{ text(tty.path) }}</span></el-descriptions-item>
        <el-descriptions-item label="本地链接"><span class="mono">{{ text(tty.link) }}</span></el-descriptions-item>
        <el-descriptions-item label="PTY"><span class="mono">{{ text(tty.pts) }}</span></el-descriptions-item>
        <el-descriptions-item label="参数">{{ ttyParam }}</el-descriptions-item>
      </el-descriptions>
      <div class="muted hint">任何按串口打开的工具都可以使用上面的本地链接；关闭后链接会被删除。</div>
      <el-button class="tty-close" type="danger" plain @click="closeTty">关闭串口转发</el-button>
    </div>

    <div v-else class="panel">
      <div class="panel-head">
        <h2>串口转发</h2>
        <span class="muted">设备的串口 → 本机 PTY 链接</span>
      </div>
      <el-form ref="formRef" :model="form" :rules="rules" label-position="top" @submit.prevent>
        <div class="form-row">
          <el-form-item label="设备" prop="devid" class="grow">
            <el-select
              v-model="form.devid"
              class="dev-pick"
              placeholder="选择在线设备，或直接输入设备 ID"
              filterable
              allow-create
              default-first-option
            >
              <el-option v-for="d in devices" :key="d.devid" :value="d.devid" :label="labelOf(d)" />
            </el-select>
          </el-form-item>
          <el-form-item label="设备串口" prop="path">
            <el-input v-model="form.path" class="mono w200" placeholder="/dev/ttySTM1" />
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
            <el-input v-model="form.link" class="mono w200" placeholder="/tmp/rtunnel-tty" />
          </el-form-item>
          <el-form-item class="form-act">
            <el-button type="primary" :loading="saving" @click="openTty">打开</el-button>
          </el-form-item>
        </div>
      </el-form>
      <div class="muted hint">工具里设置的波特率不会传到设备，实际参数以这里为准。关闭后重新打开会生成新的 PTY。</div>
    </div>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { api } from '../api.js'

const props = defineProps({
  status: { type: Object, default: null },
})
const emit = defineEmits(['reload', 'open'])

const formRef = ref(null)
const saving = ref(false)
const devices = ref([])
const form = reactive({
  devid: '',
  path: '/dev/ttySTM1',
  baud: 115200,
  dataBits: 8,
  parity: 'N',
  stopBits: 1,
  link: '/tmp/rtunnel-tty',
})

const tty = computed(() => (props.status && props.status.tty) || null)
const ttyParam = computed(() => {
  const t = tty.value
  if (!t) return '-'
  const par = t.parity === 1 ? 'E' : t.parity === 2 ? 'O' : 'N'
  return (t.baud || '-') + ' ' + (t.data_bits || 8) + par + (t.stop_bits || 1)
})
const devidRule = { pattern: /^[A-Za-z0-9._-]+$/, message: '只能包含字母、数字、点、下划线、短横线', trigger: 'blur' }
const rules = {
  devid: [{ required: true, message: '请选择设备', trigger: 'change' }, devidRule],
  path: [{ required: true, message: '请填写设备串口', trigger: 'blur' }],
  link: [{ required: true, message: '请填写本地链接', trigger: 'blur' }],
}

function text(v) {
  return v === undefined || v === null || v === '' ? '-' : String(v)
}

function labelOf(d) {
  return d.name ? d.devid + ' · ' + d.name : d.devid
}

async function loadDevices() {
  try {
    const r = await api('devices')
    devices.value = (r.items || []).filter((d) => d.online)
  } catch (e) {
    devices.value = []
  }
}

async function openTty() {
  try {
    await formRef.value.validate()
  } catch (e) {
    return
  }
  saving.value = true
  try {
    await api('tty', {
      method: 'POST',
      body: {
        devid: String(form.devid).trim(),
        path: form.path.trim(),
        baud: form.baud,
        data_bits: form.dataBits,
        parity: form.parity,
        stop_bits: form.stopBits,
        link: form.link.trim(),
      },
    })
    ElMessage.success('串口转发已打开')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '打开串口失败')
  } finally {
    saving.value = false
  }
}

async function closeTty() {
  try {
    await ElMessageBox.confirm('关闭后本地 PTY 链接会被删除，正在读写的工具会断开。', '关闭串口转发', {
      type: 'warning', confirmButtonText: '关闭', cancelButtonText: '取消',
    })
  } catch (e) {
    return
  }
  try {
    await api('tty?action=close', { method: 'POST', body: {} })
    ElMessage.success('串口转发已关闭')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '关闭失败')
  }
}

onMounted(loadDevices)
</script>

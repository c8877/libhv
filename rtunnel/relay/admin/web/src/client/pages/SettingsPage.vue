<template>
  <div class="page-stack">
    <div class="panel">
      <div class="panel-head">
        <h2>连接与鉴权</h2>
        <span class="muted mono">保存到 {{ (status && status.db) || '-' }}</span>
      </div>
      <el-form ref="connRef" :model="connForm" :rules="connRules" label-position="top" @submit.prevent>
        <div class="form-row">
          <el-form-item label="relay 地址" prop="server">
            <el-input
              id="conn-server"
              v-model="connForm.server"
              class="mono w260"
              placeholder="192.168.1.133:18443"
              @input="connDirty = true"
            />
          </el-form-item>
          <el-form-item label="隧道端口" prop="port">
            <el-input-number
              id="conn-port"
              v-model="connForm.port"
              class="w120"
              :min="1"
              :max="65535"
              :controls="false"
              @change="connDirty = true"
            />
          </el-form-item>
          <el-form-item label="接入令牌" prop="token" class="grow">
            <el-input
              id="conn-token"
              v-model="connForm.token"
              type="password"
              show-password
              autocomplete="off"
              :placeholder="tokenPlaceholder"
              @input="connDirty = true"
            />
          </el-form-item>
          <el-form-item class="form-act">
            <el-button type="primary" :loading="connSaving" @click="saveConn">保存并重连</el-button>
          </el-form-item>
        </div>
      </el-form>
      <div class="muted hint">
        地址写 relay 的隧道端口，部署包默认 <span class="mono">18443</span>；管理台网页是
        <span class="mono">https://host:9443</span>，不能拿来连隧道。地址里带端口时，「隧道端口」不生效。
      </div>
      <div class="muted hint">
        令牌用于访问设备鉴权，明文保存在本机配置库（目录 0700、文件 0600）；已配置时留空表示不修改。
      </div>
    </div>

    <div class="grid-2">
      <div class="panel">
        <div class="panel-head"><h2>连接状态</h2></div>
        <el-descriptions :column="1" size="small" border>
          <el-descriptions-item label="状态">
            <span id="ov-state">{{ stateText }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="当前 relay">
            <span id="ov-endpoint" class="mono">{{ text(status && status.endpoint) }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="账号">
            <span id="ov-user">{{ text(status && status.user) }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="运行时长">
            {{ fmtUptime(status && status.uptime) }}
          </el-descriptions-item>
          <el-descriptions-item label="地址列表">
            <span id="ov-endpoints">{{ endpointsText }}</span>
          </el-descriptions-item>
        </el-descriptions>
        <el-alert
          v-if="lastError"
          class="last-error"
          type="error"
          :closable="false"
          show-icon
          :title="lastError"
        />
      </div>

      <div class="panel">
        <div class="panel-head"><h2>SOCKS5</h2></div>
        <el-form :model="socksForm" label-position="top" @submit.prevent>
          <div class="form-row">
            <el-form-item label="启用">
              <el-switch id="socks-enabled" v-model="socksForm.enabled" @change="socksDirty = true" />
            </el-form-item>
            <el-form-item label="监听地址">
              <el-input
                id="socks-host"
                v-model="socksForm.host"
                class="mono w160"
                :disabled="!socksForm.enabled"
                placeholder="127.0.0.1"
                @input="socksDirty = true"
              />
            </el-form-item>
            <el-form-item label="端口">
              <el-input-number
                id="socks-port"
                v-model="socksForm.port"
                class="w120"
                :min="1"
                :max="65535"
                :controls="false"
                :disabled="!socksForm.enabled"
                @change="socksDirty = true"
              />
            </el-form-item>
            <el-form-item class="form-act">
              <el-button type="primary" :loading="socksSaving" @click="saveSocks">应用</el-button>
            </el-form-item>
          </div>
        </el-form>
        <div class="muted hint">{{ socksHint }}</div>
      </div>
    </div>
  </div>
</template>

<script setup>
import { computed, reactive, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import { api } from '../api.js'

const props = defineProps({
  status: { type: Object, default: null },
})
const emit = defineEmits(['reload'])

const connRef = ref(null)
const connSaving = ref(false)
const socksSaving = ref(false)
// 用户改过、还没保存的表单不能被 2s 轮询覆盖；保存成功后再用后端值回填。
const connDirty = ref(false)
const socksDirty = ref(false)

const connForm = reactive({ server: '', port: 18443, token: '' })
const socksForm = reactive({ enabled: false, host: '127.0.0.1', port: 1080 })

const connRules = {
  server: [{ required: true, message: '请填写 relay 地址', trigger: 'blur' }],
  port: [
    { required: true, message: '请填写隧道端口', trigger: 'change' },
    { type: 'number', min: 1, max: 65535, message: '端口范围 1-65535', trigger: 'change' },
  ],
  token: [{
    trigger: 'blur',
    validator: (rule, value, cb) => {
      const v = String(value || '').trim()
      if (!v || v.startsWith('rtk-')) cb()
      else cb(new Error('接入令牌以 rtk- 开头'))
    },
  }],
}

const stateText = computed(() => {
  const d = props.status
  if (!d) return '正在读取状态'
  if (!d.auth_configured) return '未配置令牌'
  if (!d.server && !(d.endpoints && d.endpoints.length)) return '未配置 relay 地址'
  return d.online ? '已连接 relay' : (d.state === 'authing' ? '认证中' : '等待重连')
})
const endpointsText = computed(() => {
  const d = props.status
  return d && d.endpoints && d.endpoints.length ? d.endpoints.join('  ·  ') : '-'
})
const lastError = computed(() => {
  const d = props.status
  return d && !d.online ? (d.last_error || '') : ''
})
const tokenPlaceholder = computed(() => {
  return props.status && props.status.auth_configured ? '已配置，留空保持不变' : 'rtk-...'
})
const socksHint = computed(() => {
  const d = props.status
  if (d && d.socks && d.socks.uds) {
    return '当前使用 Unix Socket: ' + d.socks.uds + '（应用后切换到 TCP）'
  }
  return '非回环监听需要谨慎；SOCKS5 地址就是设备 devid，域名不解析。'
})

function text(v) {
  return v === undefined || v === null || v === '' ? '-' : String(v)
}

function fmtUptime(s) {
  s = Math.max(0, Number(s) || 0)
  const d = Math.floor(s / 86400)
  const h = Math.floor((s % 86400) / 3600)
  const m = Math.floor((s % 3600) / 60)
  if (d) return d + ' 天 ' + h + ' 小时'
  if (h) return h + ' 小时 ' + m + ' 分'
  return m + ' 分 ' + Math.floor(s % 60) + ' 秒'
}

watch(() => props.status, (d) => {
  if (!d) return
  if (!connDirty.value) {
    connForm.server = d.server || ''
    connForm.port = d.port || 18443
  }
  if (!socksDirty.value) {
    const s = d.socks || {}
    socksForm.enabled = !!s.enabled
    socksForm.host = s.host || '127.0.0.1'
    socksForm.port = s.port || 1080
  }
}, { immediate: true })

async function valid(formRef) {
  try {
    await formRef.value.validate()
    return true
  } catch (e) {
    return false
  }
}

async function saveConn() {
  if (!(await valid(connRef))) return
  connSaving.value = true
  try {
    const body = { server: connForm.server.trim(), port: connForm.port }
    const token = connForm.token.trim()
    if (token) body.token = token
    const r = await api('connection', { method: 'POST', body })
    if (r.warning) ElMessage.warning(r.warning)
    else ElMessage.success('连接配置已保存')
    connDirty.value = false
    connForm.token = ''
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '保存失败')
  } finally {
    connSaving.value = false
  }
}

async function saveSocks() {
  if (socksForm.enabled && (!socksForm.host.trim() || !socksForm.port)) {
    ElMessage.warning('启用 SOCKS5 需要填写监听地址和端口')
    return
  }
  socksSaving.value = true
  try {
    const r = await api('socks', {
      method: 'POST',
      body: { enabled: socksForm.enabled, host: socksForm.host.trim(), port: socksForm.port },
    })
    if (r.warning) ElMessage.warning(r.warning)
    else ElMessage.success(socksForm.enabled ? 'SOCKS5 已启动' : 'SOCKS5 已停止')
    socksDirty.value = false
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '应用失败')
  } finally {
    socksSaving.value = false
  }
}
</script>

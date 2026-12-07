<!--
  设备管理：身份 / 时间与时钟 / 电源 / Agent 能力摘要。

  这里只做「设备本身」的配置，进程、服务、外设等运行期操作在各自的 tab。
  所有写操作都走 sysop（host_set / time_set / rtc_sync）与已有的 /power，
  权限与 root 判定在 agent 侧再做一次，页面只负责把不能用的按钮变灰。
-->
<template>
  <div class="devpanel">
    <el-alert v-if="err" type="error" :closable="false" show-icon :title="err" />

    <div class="dp-grid">
      <section class="dp-card">
        <header class="dp-head">
          <span class="dp-title">身份</span>
          <span class="muted">主机名、系统与运行时长</span>
          <span class="spacer" />
          <el-button size="small" :loading="loading" @click="load(true)">刷新</el-button>
        </header>

        <div class="dp-kv">
          <span>设备 ID</span><b class="mono">{{ devid }}</b>
          <span>Agent</span><b>{{ agentVersion || '—' }}</b>
          <span>系统</span><b :title="host.os || ''">{{ host.os || '—' }}</b>
          <span>内核</span><b class="mono">{{ host.kernel || '—' }}</b>
          <span>架构</span><b class="mono">{{ host.arch || '—' }}</b>
          <span>运行时长</span><b>{{ upFor }}</b>
          <span>启动于</span><b>{{ bootAt }}</b>
        </div>

        <el-form class="dp-form" inline @submit.prevent="saveHostname">
          <el-form-item label="主机名">
            <el-input v-model="hostname" class="w220" maxlength="63" clearable
                      :disabled="!canHostSet" placeholder="如 rt-stm32-01" />
          </el-form-item>
          <el-form-item>
            <el-button type="primary" :loading="savingName" :disabled="!canHostSet"
                       @click="saveHostname">保存</el-button>
          </el-form-item>
        </el-form>
        <div class="dp-hint">
          同时写入 <span class="mono">/etc/hostname</span> 与运行时主机名，重启后保持；
          <template v-if="!canHostSet">需要 <span class="mono">device.sysop.write</span> 与 root 提权。</template>
        </div>
      </section>

      <section class="dp-card">
        <header class="dp-head">
          <span class="dp-title">时间与时钟</span>
          <span class="muted">设备时间、时区、NTP 与 RTC</span>
        </header>

        <div class="dp-kv">
          <span>设备时间</span>
          <b class="mono">{{ nowText }}<span class="dp-delta" :class="{ warn: driftWarn }">{{ driftText }}</span></b>
          <span>时区</span><b>{{ host.timezone || '—' }}</b>
          <span>NTP</span>
          <b>
            <el-tag size="small" effect="plain" :type="ntpTag.type">{{ ntpTag.text }}</el-tag>
            <span v-if="host.ntp" class="muted small"> · 服务{{ host.ntp === 'yes' ? '已开启' : '已关闭' }}</span>
          </b>
          <span>RTC</span>
          <b class="mono">
            <template v-if="host.rtc">
              {{ host.rtc.name }} {{ host.rtc.date }} {{ host.rtc.time }}
            </template>
            <span v-else class="muted">未检测到 /sys/class/rtc</span>
          </b>
        </div>

        <el-form class="dp-form time-form" label-width="72px" @submit.prevent="applyTime">
          <el-form-item label="时区">
            <el-select v-model="timeForm.timezone" class="w220" filterable allow-create default-first-option
                       :disabled="!canTimeSet" placeholder="选择或输入 IANA 时区">
              <el-option v-for="z in ZONES" :key="z" :label="z" :value="z" />
            </el-select>
          </el-form-item>
          <el-form-item label="NTP">
            <el-switch v-model="timeForm.ntp" active-text="自动校时" :disabled="!canTimeSet || !host.timedatectl" />
            <span v-if="!host.timedatectl" class="muted small">设备没有 timedatectl，改用 RTC 同步</span>
          </el-form-item>
          <el-form-item label="校时">
            <el-date-picker v-model="timeForm.at" type="datetime" class="w220"
                            :disabled="!canTimeSet" placeholder="选择要设置的时间"
                            :shortcuts="TIME_SHORTCUTS" />
            <el-button class="dp-now" :disabled="!canTimeSet" @click="useBrowserTime">用本机时间</el-button>
          </el-form-item>
          <el-form-item>
            <el-button type="primary" :loading="savingTime" :disabled="!canTimeSet || !timeDirty"
                       @click="applyTime">应用</el-button>
            <el-button v-if="timeDirty" @click="resetTimeForm">撤销</el-button>
          </el-form-item>
        </el-form>

        <div class="dp-hint">
          校时会先把 NTP 临时关掉再设时间，然后恢复。RTC 通常存 UTC，显示的钟点与系统时间差一个时区属正常。
        </div>
        <div class="dp-actions">
          <el-button size="small" :loading="rtcBusy === 'hw'" :disabled="!canRtc || !host.hwclock"
                     @click="rtcSync('hw')">系统 → RTC</el-button>
          <el-button size="small" :loading="rtcBusy === 'system'" :disabled="!canRtc || !host.hwclock"
                     @click="rtcSync('system')">RTC → 系统</el-button>
          <span v-if="!host.hwclock" class="muted small">缺少 hwclock，无法写入 RTC</span>
        </div>
      </section>

      <section class="dp-card">
        <header class="dp-head">
          <span class="dp-title">电源</span>
          <span class="muted">重启与关机</span>
        </header>
        <div class="dp-power">
          <div class="dp-power-item">
            <div class="dp-power-name">重启</div>
            <div class="dp-power-tip muted">约 1 秒后断开，agent 会自己重连。</div>
            <el-button type="warning" plain :disabled="!canPower('reboot')" @click="power('reboot')">重启设备</el-button>
          </div>
          <div class="dp-power-item">
            <div class="dp-power-name">关机</div>
            <div class="dp-power-tip muted">关机后需要现场或远程上电才能恢复。</div>
            <el-button type="danger" plain :disabled="!canPower('poweroff')" @click="power('poweroff')">关闭设备</el-button>
          </div>
        </div>
        <div class="dp-hint">
          两个动作都要输入设备 root 密码确认；agent 侧对应能力未开启时按钮不可用。
        </div>
      </section>

      <section class="dp-card">
        <header class="dp-head">
          <span class="dp-title">Agent 能力</span>
          <span class="muted">当前接入权限下的可用功能</span>
          <span class="spacer" />
          <el-button v-if="canEditCaps" size="small" link type="primary" @click="$emit('caps')">调整 →</el-button>
        </header>
        <div class="dp-caps">
          <el-tag v-for="c in capTags" :key="c.text" size="small" effect="plain" :type="c.type">{{ c.text }}</el-tag>
          <span v-if="!capTags.length" class="muted">未上报能力</span>
        </div>
        <div class="dp-kv caps-kv">
          <span>提权</span>
          <b>
            <el-tag v-if="info" size="small" effect="plain"
                    :type="info.root ? 'success' : 'warning'">
              {{ info.priv === 'root' ? 'root' : (info.priv === 'helper' ? 'root（辅助服务）' : '非 root') }}
            </el-tag>
            <span v-else class="muted">读取中…</span>
          </b>
          <span>监听端口</span><b class="mono">{{ portText }}</b>
          <span>串口</span><b class="mono">{{ ttyText }}</b>
        </div>
      </section>
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { time } from '@/shared/utils.js'

const props = defineProps({
  devid: { type: String, required: true },
  agentVersion: { type: String, default: '' },
  caps: { type: Object, default: () => ({}) },
  isLocal: { type: Boolean, default: false },
})
const emit = defineEmits(['caps', 'refresh'])

const ZONES = [
  'Asia/Shanghai', 'Asia/Hong_Kong', 'Asia/Taipei', 'Asia/Tokyo', 'Asia/Seoul',
  'Asia/Singapore', 'Asia/Bangkok', 'Asia/Kolkata', 'Asia/Dubai',
  'Europe/London', 'Europe/Berlin', 'Europe/Paris', 'Europe/Moscow',
  'America/New_York', 'America/Chicago', 'America/Denver', 'America/Los_Angeles',
  'UTC',
]
const TIME_SHORTCUTS = [
  { text: '现在', value: () => new Date() },
  { text: '整点', value: () => { const d = new Date(); d.setMinutes(0, 0, 0); return d } },
]

const loading = ref(false)
const err = ref('')
const host = reactive({})
const info = ref(null)

const hostname = ref('')
const savingName = ref(false)

const timeForm = reactive({ timezone: '', ntp: false, at: null })
const savingTime = ref(false)
const rtcBusy = ref('')

const nowMs = ref(Date.now())
let tick = null
let poll = null
let loadedAt = Date.now()

const apiBase = computed(() => '/api/v1/agents/' + encodeURIComponent(props.devid) + '/sysop')

async function call(op, params) {
  const r = await Api.post(apiBase.value, { op, params: params || {} })
  if (!r || r.ok !== true) throw new Error((r && r.error) || '设备没有返回结果')
  return r.data || {}
}

async function load(notify) {
  loading.value = true
  err.value = ''
  try {
    const [h, inf] = await Promise.all([
      call('host'),
      call('info').catch(() => null),
    ])
    Object.keys(host).forEach((k) => delete host[k])
    Object.assign(host, h || {})
    if (inf) info.value = inf
    hostname.value = host.hostname || ''
    resetTimeForm()
    if (h && h.now) nowMs.value = Number(h.now) * 1000
    if (notify) ElMessage.success('已刷新')
  } catch (e) {
    err.value = e.message || String(e)
  } finally {
    loading.value = false
  }
}

function resetTimeForm() {
  timeForm.timezone = host.timezone || ''
  timeForm.ntp = host.ntp === 'yes'
  timeForm.at = null
}

const timeDirty = computed(() =>
  (timeForm.timezone && timeForm.timezone !== (host.timezone || '')) ||
  (host.timedatectl && timeForm.ntp !== (host.ntp === 'yes')) ||
  !!timeForm.at)

const canTimeSet = computed(() => can('device.sysop.write'))
const canHostSet = computed(() => can('device.sysop.write'))
const canRtc = computed(() => can('device.sysop.write'))
const canEditCaps = computed(() => !props.isLocal && can('device.caps.write'))

function canPower(action) {
  if (props.isLocal) return false
  if (!can('device.power')) return false
  const c = props.caps || {}
  return action === 'reboot' ? !!c.reboot : !!c.poweroff
}

const upFor = computed(() => {
  const s = Number(host.uptime_sec) || 0
  if (!s) return '—'
  const d = Math.floor(s / 86400)
  const h = Math.floor((s % 86400) / 3600)
  const m = Math.floor((s % 3600) / 60)
  if (d) return `${d} 天 ${h} 小时`
  if (h) return `${h} 小时 ${m} 分`
  return `${m} 分`
})

const bootAt = computed(() => (host.boot_epoch ? time(Number(host.boot_epoch) * 1000) : '—'))

const nowText = computed(() => {
  if (!host.now) return '—'
  return new Date(nowMs.value).toLocaleString('zh-CN', { hour12: false })
})

// 设备与浏览器时钟的偏差：超过 60 秒算明显不对，提示校时
const driftSec = computed(() => {
  if (!host.now) return 0
  return Math.round((nowMs.value - Date.now()) / 1000)
})
const driftWarn = computed(() => Math.abs(driftSec.value) > 60)
const driftText = computed(() => {
  const d = driftSec.value
  if (!d) return ''
  return '（比本机' + (d > 0 ? '快 ' : '慢 ') + Math.abs(d) + ' 秒）'
})

const ntpTag = computed(() => {
  if (host.ntp_synced === 1) return { type: 'success', text: '已同步' }
  if (host.ntp_synced === 0) return { type: 'warning', text: '未同步' }
  return { type: 'info', text: '未知' }
})

const capTags = computed(() => {
  const c = props.caps || {}
  const out = []
  if ((c.ports || []).length) out.push({ text: c.ports.length + ' 个端口', type: 'success' })
  if (c.shell) out.push({ text: 'Shell', type: 'success' })
  if (c.fs) out.push({ text: c.fs_rw ? '文件读写' : '文件只读', type: 'info' })
  if (c.svc) out.push({ text: '服务管理', type: 'info' })
  if (c.svc_rw) out.push({ text: '服务控制', type: 'warning' })
  if (c.ota) out.push({ text: 'OTA', type: 'info' })
  if (c.reboot) out.push({ text: '可重启', type: 'warning' })
  if (c.poweroff) out.push({ text: '可关机', type: 'danger' })
  if (c.local_web) out.push({ text: '本地页', type: 'primary' })
  return out
})

const portText = computed(() => {
  const p = (props.caps && props.caps.ports) || []
  return p.length ? p.join(', ') : '—'
})
const ttyText = computed(() => {
  const t = (props.caps && props.caps.allow_tty) || []
  if (Array.isArray(t)) return t.length ? t.join(', ') : '未开放'
  return '未开放'
})

async function saveHostname() {
  const name = hostname.value.trim()
  if (!name) {
    ElMessage.warning('主机名不能为空')
    return
  }
  savingName.value = true
  try {
    const d = await call('host_set', { hostname: name })
    if (d.warning) ElMessage.warning(d.warning)
    else ElMessage.success('主机名已更新')
    await load(false)
    emit('refresh')
  } catch (e) {
    ElMessage.error('保存失败：' + (e.message || e))
  } finally {
    savingName.value = false
  }
}

function useBrowserTime() {
  timeForm.at = new Date()
}

async function applyTime() {
  const params = {}
  if (timeForm.timezone && timeForm.timezone !== (host.timezone || '')) params.timezone = timeForm.timezone
  if (host.timedatectl && timeForm.ntp !== (host.ntp === 'yes')) params.ntp = timeForm.ntp
  if (timeForm.at) params.epoch = Math.floor(new Date(timeForm.at).getTime() / 1000)
  if (!Object.keys(params).length) return
  savingTime.value = true
  try {
    const d = await call('time_set', params)
    const changed = (d.changed || []).join('、')
    ElMessage.success(changed ? '已更新：' + changed : '时间配置已更新')
    await load(false)
  } catch (e) {
    ElMessage.error('设置失败：' + (e.message || e))
  } finally {
    savingTime.value = false
  }
}

async function rtcSync(to) {
  rtcBusy.value = to
  try {
    await call('rtc_sync', { to })
    ElMessage.success(to === 'hw' ? '系统时间已写入 RTC' : '已用 RTC 时间校准系统')
    await load(false)
  } catch (e) {
    ElMessage.error('同步失败：' + (e.message || e))
  } finally {
    rtcBusy.value = ''
  }
}

async function power(action) {
  const label = action === 'reboot' ? '重启' : '关机'
  const tip = action === 'reboot'
    ? '设备会在约 1 秒后断开，随后自动重连。'
    : '关机后需要现场或远程上电才能恢复。'
  let password = ''
  try {
    const r = await ElMessageBox.prompt(
      `确定要${label}设备 ${props.devid} 吗？${tip}请输入设备 root 密码确认。`,
      `${label}设备`,
      {
        type: 'warning',
        confirmButtonText: label,
        cancelButtonText: '取消',
        inputType: 'password',
        inputPlaceholder: 'root 密码',
        inputValidator: (v) => (v && v.length ? true : '请输入 root 密码'),
      },
    )
    password = r.value
  } catch {
    return
  }
  try {
    const r = await Api.post('/api/v1/agents/' + encodeURIComponent(props.devid) + '/power',
      { action, delay_ms: 1000, password })
    if (r && r.ok) ElMessage.success(`${label}指令已下发`)
    else ElMessage.error(`${label}失败：` + ((r && r.error) || '未知错误'))
  } catch (e) {
    ElMessage.error(`${label}失败：` + (e.message || e))
  }
}

onMounted(() => {
  loadedAt = Date.now()
  load(false)
  // 设备时间只要按本地节拍走，不必每 5 秒去设备上取一次
  tick = setInterval(() => { nowMs.value += 1000 }, 1000)
  poll = setInterval(() => {
    if (!document.hidden && !savingName.value && !savingTime.value) load(false)
  }, 30000)
})
onBeforeUnmount(() => {
  if (tick) clearInterval(tick)
  if (poll) clearInterval(poll)
})
</script>

<style scoped>
.devpanel {
  display: flex;
  flex-direction: column;
  gap: 14px;
}

.dp-grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  align-items: start;
  gap: 14px;
}

.dp-card {
  background: var(--el-bg-color-overlay, #fff);
  border: 1px solid var(--el-border-color-lighter, #ebeef5);
  border-radius: 8px;
  padding: 14px 16px;
  min-width: 0;
}

.dp-head {
  display: flex;
  align-items: baseline;
  gap: 8px;
  margin-bottom: 12px;
  flex-wrap: wrap;
}

.dp-title {
  font-weight: 600;
  font-size: 15px;
}

.dp-kv {
  display: grid;
  grid-template-columns: 84px minmax(0, 1fr);
  gap: 8px 12px;
  align-items: baseline;
  margin-bottom: 12px;
}

.dp-kv > span {
  color: var(--el-text-color-secondary, #909399);
  font-size: 13px;
}

.dp-kv > b {
  font-weight: 500;
  min-width: 0;
  overflow-wrap: anywhere;
}

.caps-kv {
  margin-top: 14px;
  margin-bottom: 0;
}

.dp-form {
  margin-bottom: 4px;
}

.dp-form :deep(.el-form-item) {
  margin-bottom: 10px;
}

.w220 {
  width: 220px;
}

.dp-now {
  margin-left: 8px;
}

.dp-hint {
  color: var(--el-text-color-secondary, #909399);
  font-size: 12px;
  line-height: 1.6;
}

.dp-delta {
  margin-left: 8px;
  font-size: 12px;
  color: var(--el-text-color-secondary, #909399);
}

.dp-delta.warn {
  color: var(--el-color-warning, #e6a23c);
}

.dp-actions {
  display: flex;
  align-items: center;
  gap: 8px;
  margin-top: 10px;
  flex-wrap: wrap;
}

.dp-power {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 12px;
}

.dp-power-item {
  border: 1px solid var(--el-border-color-lighter, #ebeef5);
  border-radius: 6px;
  padding: 10px 12px;
  display: flex;
  flex-direction: column;
  gap: 6px;
  align-items: flex-start;
}

.dp-power-name {
  font-weight: 600;
}

.dp-power-tip {
  font-size: 12px;
  line-height: 1.5;
}

.dp-caps {
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
}

@media (max-width: 900px) {
  .dp-grid {
    grid-template-columns: minmax(0, 1fr);
  }
}

@media (max-width: 720px) {
  .dp-power {
    grid-template-columns: minmax(0, 1fr);
  }

  .w220 {
    width: 100%;
  }

  .dp-kv {
    grid-template-columns: 76px minmax(0, 1fr);
  }
}
</style>

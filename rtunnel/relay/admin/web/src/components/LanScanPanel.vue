<template>
  <div class="lan-wrap">
    <div class="lan-target">
      <span class="lan-label">目标</span>
      <el-input
        v-model="target"
        size="small"
        class="lan-cidr"
        placeholder="留空扫本机所在网段，如 192.168.1.0/24"
        @keyup.enter="onEnter"
      />
      <el-button link size="small" @click="fillLocal">用本机网段</el-button>
      <span class="spacer" />
      <el-tag v-if="nmapCap === 1" size="small" type="success" effect="plain">
        nmap {{ shortVersion || '已安装' }}
      </el-tag>
      <el-tag v-else-if="nmapCap === 0" size="small" type="danger" effect="plain">未安装 nmap</el-tag>
      <el-tag v-else size="small" type="info" effect="plain">nmap 状态未知</el-tag>
    </div>

    <el-tabs v-model="tab" type="border-card" tab-position="left" class="lan-tabs">
      <!-- ------------------------------------------------ 接入 -->
      <el-tab-pane label="接入新主机" name="access">
        <div class="lan-tab-body">
          <div class="lan-tip">
            <span>只探一个端口，找装了 SSH 的主机；点「接入」经这台设备装 agent。</span>
            <span class="muted">需要更深的信息用上面的扫描场景。</span>
          </div>
          <div class="lan-quick">
            <span class="lan-label">端口</span>
            <el-input-number v-model="port" size="small" :min="1" :max="65535" :controls="false" class="lan-port" />
            <el-select v-model="engine" size="small" class="lan-engine">
              <el-option label="自动" value="auto" />
              <el-option label="内置 TCP" value="tcp" />
              <el-option label="nmap" value="nmap" />
            </el-select>
            <el-button size="small" type="primary" :loading="scanning" @click="scan">扫描</el-button>
            <span class="spacer" />
            <span v-if="lastCidr" class="muted mono">上次 {{ lastCidr }} · {{ lastMs }} ms</span>
          </div>

          <el-alert v-if="err" :title="err" type="error" :closable="false" show-icon class="lan-alert" />

          <el-table v-loading="scanning" :data="rows" size="small" class="lan-table" empty-text="还没有结果，点「扫描」">
            <el-table-column label="地址" min-width="150">
              <template #default="{ row }">
                <span class="mono">{{ row.host }}</span><span class="muted">:{{ row.port }}</span>
              </template>
            </el-table-column>
            <el-table-column label="RTT" width="90">
              <template #default="{ row }">
                <span class="mono muted">{{ row.rtt_ms != null ? row.rtt_ms + ' ms' : '—' }}</span>
              </template>
            </el-table-column>
            <el-table-column label="状态" width="120">
              <template #default="{ row }">
                <el-tag v-if="row.known" size="small" type="info">已登记</el-tag>
                <el-tag v-else size="small" type="success" effect="plain">新主机</el-tag>
              </template>
            </el-table-column>
            <el-table-column label="操作" width="100" align="right">
              <template #default="{ row }">
                <el-button size="small" :disabled="!canWrite" @click="openDeploy(row)">接入</el-button>
              </template>
            </el-table-column>
          </el-table>
        </div>
      </el-tab-pane>

      <!-- ------------------------------------------------ nmap 场景 -->
      <el-tab-pane v-for="s in SCENARIOS" :key="s.id" :label="s.label" :name="s.id" lazy>
        <NmapPanel
          :devid="devid"
          :target="target"
          :profile="s.id"
          :nmap-cap="nmapCap"
          :can-write="canWrite"
          @deploy="openDeploy"
        />
      </el-tab-pane>
    </el-tabs>

    <el-dialog v-model="dlg" title="经设备接入新主机" width="520px" destroy-on-close>
      <el-form ref="formRef" :model="form" :rules="rules" label-width="96px" @submit.prevent>
        <el-form-item label="目标主机">
          <span class="mono">{{ form.host }}:{{ form.port }}</span>
          <span class="muted lan-via">经 {{ devid }}</span>
        </el-form-item>
        <el-form-item label="SSH 用户" prop="username">
          <el-input v-model="form.username" placeholder="root">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="lan.deploy.host" :values="aiValues"
                        :context="aiContext" focus="username" @apply="applyAi" />
            </template>
          </el-input>
        </el-form-item>
        <el-form-item label="密码" prop="secret">
          <el-input v-model="form.secret" type="password" show-password placeholder="登录密码，只保存在 relay" />
        </el-form-item>
        <el-form-item label="sudo">
          <el-switch v-model="form.sudo" active-text="需要 sudo 提权" />
        </el-form-item>
        <el-form-item label="安装包">
          <el-radio-group v-model="form.variant">
            <el-radio-button value="web">web</el-radio-button>
            <el-radio-button value="lite">lite</el-radio-button>
          </el-radio-group>
        </el-form-item>
        <el-form-item label="relay 地址" prop="server">
          <el-input v-model="form.server" placeholder="host:port" />
        </el-form-item>
        <el-form-item label="允许端口">
          <el-input v-model="form.allow" placeholder="22,8080，留空不开放">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="lan.deploy.host" :values="aiValues"
                        :context="aiContext" focus="allow" @apply="applyAi" />
            </template>
          </el-input>
        </el-form-item>
        <el-form-item label="设备 ID">
          <el-input v-model="form.devid" placeholder="auto" />
          <div class="muted lan-hint">auto 表示按目标机 MAC 生成，与一键安装一致</div>
        </el-form-item>
      </el-form>

      <div v-if="jobId" class="lan-job">
        <div class="lan-job-head">
          <el-tag size="small" :type="jobTag">{{ jobStatus }}</el-tag>
          <span class="muted">作业 #{{ jobId }} · {{ jobStep }}</span>
        </div>
        <pre class="lan-log mono">{{ jobLog }}</pre>
        <div v-if="jobError" class="lan-err">{{ jobError }}</div>
      </div>

      <template #footer>
        <el-button @click="dlg = false">关闭</el-button>
        <AiAssist v-if="aiReady" mode="form" form-key="lan.deploy.host"
                  :values="aiValues" :context="aiContext" @apply="applyAi" />
        <el-button type="primary" :loading="deploying" :disabled="!!jobId && jobRunning" @click="submit">
          {{ jobId && !jobRunning ? '重新部署' : '开始部署' }}
        </el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, defineAsyncComponent, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import { can } from '@/shared/store.js'
import AiAssist from '@/components/AiAssist.vue'
import { applyAssist, noteAssistSubmit } from '@/shared/ai-assist.js'
import { Api } from '@/shared/api.js'
import { SCENARIOS } from '@/shared/nmap-scenarios.js'

const NmapPanel = defineAsyncComponent(() => import('@/components/NmapPanel.vue'))

const props = defineProps({
  devid: { type: String, default: '' },
  sys: { type: Object, default: null },
  canWrite: { type: Boolean, default: false },
  // 当前场景由 URL 决定；默认「接入新主机」不写进 URL
  sub: { type: String, default: '' },
})
const emit = defineEmits(['sub'])

const validTab = (v) => v === 'access' || SCENARIOS.some((s) => s.id === v)
const tab = ref(validTab(props.sub) ? props.sub : 'access')
watch(() => props.sub, (v) => {
  const next = validTab(v) ? v : 'access'
  if (next !== tab.value) tab.value = next
})
watch(tab, (v) => {
  const want = v === 'access' ? '' : v
  if (want !== (props.sub || '')) emit('sub', want)
})
const target = ref('')

const nmapCap = computed(() => {
  const c = (props.sys && props.sys.caps) || null
  if (!c || c.nmap === undefined) return -1
  return c.nmap ? 1 : 0
})
const nmapVersion = computed(() => ((props.sys && props.sys.caps && props.sys.caps.nmap_version) || ''))
const shortVersion = computed(() => {
  const m = nmapVersion.value.match(/Nmap version\s+([0-9.]+)/i)
  return m ? 'v' + m[1] : nmapVersion.value
})

function localCidr() {
  const nics = (props.sys && props.sys.nics) || []
  for (const n of nics) {
    const ip = String(n.ip || '')
    const m = ip.match(/^(\d+)\.(\d+)\.(\d+)\.\d+$/)
    if (!m) continue
    const a = Number(m[1])
    const b = Number(m[2])
    const priv = a === 10 || (a === 172 && b >= 16 && b <= 31) || (a === 192 && b === 168)
    if (priv) return `${m[1]}.${m[2]}.${m[3]}.0/24`
  }
  return ''
}

function fillLocal() {
  const c = localCidr()
  if (!c) {
    ElMessage.warning('设备没有可用的私有 IPv4 地址，手动填网段')
    return
  }
  target.value = c
}

onMounted(() => {
  if (!target.value) target.value = localCidr()
})
watch(
  () => props.sys,
  () => {
    if (!target.value) target.value = localCidr()
  },
)

// ---------------------------------------------------------------- 快速接入
const port = ref(22)
const engine = ref('auto')
const scanning = ref(false)
const err = ref('')
const rows = ref([])
const lastCidr = ref('')
const lastMs = ref(0)

function onEnter() {
  if (tab.value !== 'access') return
  scan()
}

async function scan() {
  if (scanning.value) return
  err.value = ''
  scanning.value = true
  try {
    const r = await Api.post(`/api/v1/agents/${encodeURIComponent(props.devid)}/scan`, {
      cidr: target.value.trim(),
      port: port.value,
      engine: engine.value,
    })
    if (!r || r.ok === false) {
      err.value = (r && r.error) || '扫描失败'
      rows.value = (r && r.items) || []
      return
    }
    rows.value = r.items || []
    lastCidr.value = r.cidr || target.value
    lastMs.value = r.duration_ms || 0
    if (!rows.value.length) ElMessage.info('这个网段没扫到开着 SSH 的主机')
  } catch (e) {
    err.value = e.message
  } finally {
    scanning.value = false
  }
}

// ---------------------------------------------------------------- 接入
const dlg = ref(false)
const formRef = ref(null)
const deploying = ref(false)
const form = reactive({
  host: '',
  port: 22,
  username: 'root',
  secret: '',
  sudo: true,
  variant: 'web',
  server: '',
  allow: '22',
  devid: 'auto',
})
const rules = {
  username: [{ required: true, message: '填 SSH 用户名', trigger: 'blur' }],
  secret: [{ required: true, message: '填登录密码', trigger: 'blur' }],
  server: [{ required: true, message: '填 relay 的 host:port', trigger: 'blur' }],
}

const aiReady = computed(() => can('ai.chat') && props.canWrite)
// 密码不交给模型：字段里只放用户名、提权、包类型、端口
const aiValues = computed(() => ({
  username: form.username, sudo: String(form.sudo), variant: form.variant, allow: form.allow,
}))
const aiContext = computed(() => ({
  target: form.host, port: form.port, via: props.devid,
}))
function applyAi(r) {
  const { applied } = applyAssist(form, r, { bools: ['sudo'] })
  if (applied) ElMessage.success('已填入建议值，密码仍需你自己填')
}

const jobId = ref(0)
const jobStatus = ref('')
const jobStep = ref('')
const jobLog = ref('')
const jobError = ref('')
const jobRunning = computed(() => ['queued', 'running'].includes(jobStatus.value))
const jobTag = computed(() => (jobStatus.value === 'ok' ? 'success'
  : jobStatus.value === 'running' || jobStatus.value === 'queued' ? 'warning'
    : jobStatus.value ? 'danger' : 'info'))

let pollTimer = null
function stopPoll() {
  if (pollTimer) clearInterval(pollTimer)
  pollTimer = null
}

function defaultServer() {
  const h = window.location.hostname || '127.0.0.1'
  return h + ':18443'
}

function openDeploy(row) {
  if (!props.canWrite) {
    ElMessage.warning('当前角色没有部署权限')
    return
  }
  stopPoll()
  jobId.value = 0
  jobStatus.value = ''
  jobStep.value = ''
  jobLog.value = ''
  jobError.value = ''
  form.host = row.host
  form.port = Number(row.port) || port.value
  form.username = 'root'
  form.secret = ''
  form.sudo = true
  form.variant = 'web'
  form.server = defaultServer()
  form.allow = '22'
  form.devid = 'auto'
  dlg.value = true
}

function pickPkg(pkgs, arch, variant) {
  const list = (pkgs || []).filter((p) => p.component === 'agent' && p.arch === arch &&
    p.variant === variant)
  list.sort((a, b) => (a.version < b.version ? 1 : a.version > b.version ? -1 : 0))
  return list[0] || null
}

async function submit() {
  const ok = await formRef.value.validate().catch(() => false)
  if (!ok) return
  noteAssistSubmit('lan.deploy.host', form)
  deploying.value = true
  jobError.value = ''
  try {
    // 1) 登记主机（凭据只落在 relay）
    const h = await Api.post('/api/v1/deploy/hosts', {
      name: form.host,
      host: form.host,
      port: form.port,
      username: form.username,
      auth: 'password',
      sudo: form.sudo,
      note: `经 ${props.devid} 接入`,
      secret: form.secret,
    })
    const hostId = h && h.id
    if (!hostId) throw new Error('登记主机失败')

    // 2) 经设备探测：验证凭据、拿目标架构
    const p = await Api.post(`/api/v1/deploy/hosts/${hostId}/probe`, { via_devid: props.devid })
    if (!p || !p.ok) throw new Error((p && p.error) || '探测失败，检查凭据或网络')
    const arch = p.arch || ''
    const systemd = p.systemd

    // 3) 选这台架构的包，起作业
    const pk = await Api.get('/api/v1/deploy/packages')
    const pkg = pickPkg(pk && pk.items, arch, form.variant)
    if (!pkg) throw new Error(`文件仓库里没有 agent ${form.variant} ${arch} 的安装包`)

    const job = await Api.post('/api/v1/deploy/jobs', {
      host_id: hostId,
      component: 'agent',
      package: pkg.path,
      variant: form.variant,
      options: {
        via_devid: props.devid,
        devid: form.devid.trim() || 'auto',
        server: form.server.trim(),
        allow: form.allow.trim(),
      },
      no_units: systemd === false,
    })
    jobId.value = (job && job.id) || 0
    if (!jobId.value) throw new Error('作业创建失败')
    jobStatus.value = 'queued'
    jobStep.value = '排队'
    jobLog.value = ''
    stopPoll()
    pollTimer = setInterval(pollJob, 1200)
    pollJob()
  } catch (e) {
    jobError.value = e.message
    ElMessage.error(e.message)
  } finally {
    deploying.value = false
  }
}

async function pollJob() {
  if (!jobId.value) return
  try {
    const j = await Api.get(`/api/v1/deploy/jobs/${jobId.value}`)
    if (!j) return
    jobStatus.value = j.status || ''
    jobStep.value = j.step || ''
    jobLog.value = j.log || ''
    jobError.value = j.error || ''
    if (!jobRunning.value) {
      stopPoll()
      if (j.status === 'ok') ElMessage.success('已接入，稍等设备上线')
      else if (j.error) ElMessage.error(j.error)
    }
  } catch (e) {
    // 轮询失败不打断对话框，下一次再试
  }
}

onBeforeUnmount(stopPoll)
</script>

<style scoped>
.lan-wrap { display: flex; flex-direction: column; gap: 10px; }
.lan-target { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.lan-label { font-size: 13px; color: var(--el-text-color-regular); }
.lan-cidr { width: 320px; }
.lan-tabs { width: 100%; }
.lan-tabs :deep(.el-tabs__header.is-left) { min-width: 108px; }
.lan-tabs :deep(.el-tabs__item.is-left) { justify-content: flex-start; padding: 0 14px; font-size: 13px; }
.lan-tab-body { display: flex; flex-direction: column; gap: 10px; }
.lan-tip { display: flex; gap: 16px; flex-wrap: wrap; color: var(--el-text-color-secondary); font-size: 12.5px; }
.lan-quick { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.lan-port { width: 88px; }
.lan-engine { width: 118px; }
.lan-alert { margin: 0; }
.lan-table { width: 100%; }
.lan-via { margin-left: 10px; }
.lan-hint { font-size: 12px; margin-top: 2px; }
.lan-job { margin-top: 6px; border-top: 1px solid var(--el-border-color-lighter); padding-top: 10px; }
.lan-job-head { display: flex; align-items: center; gap: 10px; margin-bottom: 6px; }
.lan-log {
  margin: 0; max-height: 220px; overflow: auto; padding: 8px 10px; font-size: 12px;
  line-height: 1.6; background: var(--el-fill-color-light); border-radius: 6px; white-space: pre-wrap;
}
.lan-err { margin-top: 8px; color: #ef4444; font-size: 12.5px; }
</style>

<template>
  <!-- 经设备接入新主机：从局域网扫描结果里点「接入」时打开。
       凭据只发到 relay 保存，插件与设备都拿不到；安装包也从 relay 仓库里选。 -->
  <el-dialog :model-value="open" title="经设备接入新主机" width="520px" destroy-on-close
             @update:model-value="(v) => { if (!v) close() }">
    <el-form ref="formRef" :model="form" :rules="rules" label-width="96px" @submit.prevent>
      <el-form-item label="目标主机">
        <span class="mono">{{ form.host }}:{{ form.port }}</span>
        <span class="muted dd-via">经 {{ devid }}</span>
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
        <div class="muted dd-hint">auto 表示按目标机 MAC 生成，与一键安装一致</div>
      </el-form-item>
    </el-form>

    <div v-if="jobId" class="dd-job">
      <div class="dd-job-head">
        <el-tag size="small" :type="jobTag">{{ jobStatus }}</el-tag>
        <span class="muted">作业 #{{ jobId }} · {{ jobStep }}</span>
      </div>
      <pre class="dd-log mono">{{ jobLog }}</pre>
      <div v-if="jobError" class="dd-err">{{ jobError }}</div>
    </div>

    <template #footer>
      <el-button @click="close">关闭</el-button>
      <AiAssist v-if="aiReady" mode="form" form-key="lan.deploy.host"
                :values="aiValues" :context="aiContext" @apply="applyAi" />
      <el-button type="primary" :loading="deploying" :disabled="!!jobId && jobRunning" @click="submit">
        {{ jobId && !jobRunning ? '重新部署' : '开始部署' }}
      </el-button>
    </template>
  </el-dialog>
</template>

<script setup>
import { computed, onBeforeUnmount, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { can } from '@/shared/store.js'
import AiAssist from '@/components/AiAssist.vue'
import { applyAssist, noteAssistSubmit } from '@/shared/ai-assist.js'
import { Api } from '@/shared/api.js'
import { useVisiblePoll } from '@/shared/useVisiblePoll.js'

const props = defineProps({ devid: { type: String, required: true } })
const emit = defineEmits(['deployed'])

const open = ref(false)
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

const aiReady = computed(() => can('ai.chat') && can('deploy.write'))
// 密码不交给模型：字段里只放用户名、提权、包类型、端口
const aiValues = computed(() => ({
  username: form.username, sudo: String(form.sudo), variant: form.variant, allow: form.allow,
}))
const aiContext = computed(() => ({ target: form.host, port: form.port, via: props.devid }))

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

const jobPoll = useVisiblePoll(() => pollJob(), 1200, { autoStart: false, immediate: false })
function stopPoll() { jobPoll.stop() }

function defaultServer() {
  const h = window.location.hostname || '127.0.0.1'
  return h + ':18443'
}

function show(host, port) {
  stopPoll()
  jobId.value = 0
  jobStatus.value = ''
  jobStep.value = ''
  jobLog.value = ''
  jobError.value = ''
  form.host = host
  form.port = Number(port) || 22
  form.username = 'root'
  form.secret = ''
  form.sudo = true
  form.variant = 'web'
  form.server = defaultServer()
  form.allow = '22'
  form.devid = 'auto'
  open.value = true
}

function close() {
  open.value = false
  stopPoll()
}

defineExpose({ show })

function pickPkg(pkgs, arch, variant) {
  const list = (pkgs || []).filter((p) => p.component === 'agent' && p.arch === arch && p.variant === variant)
  list.sort((a, b) => (a.version < b.version ? 1 : a.version > b.version ? -1 : 0))
  return list[0] || null
}

async function submit() {
  if (!can('deploy.write')) {
    ElMessage.warning('当前角色没有部署权限')
    return
  }
  const ok = await formRef.value.validate().catch(() => false)
  if (!ok) return
  noteAssistSubmit('lan.deploy.host', form)
  deploying.value = true
  jobError.value = ''
  try {
    // 同一 host:port 已经登记过就更新凭据，不要再插一条：扫描结果里反复点「接入」
    // 很容易把「部署 → 主机」堆成一串重复记录。
    const body = {
      name: form.host,
      host: form.host,
      port: form.port,
      username: form.username,
      auth: 'password',
      sudo: form.sudo,
      note: `经 ${props.devid} 接入`,
      secret: form.secret,
    }
    let hostId = 0
    const list = await Api.get('/api/v1/deploy/hosts').catch(() => null)
    const hit = ((list && list.items) || []).find(
      (x) => x.host === form.host && Number(x.port) === Number(form.port))
    if (hit) {
      await Api.put('/api/v1/deploy/hosts/' + hit.id, body)
      hostId = hit.id
    } else {
      const h = await Api.post('/api/v1/deploy/hosts', body)
      hostId = (h && h.id) || 0
    }
    if (!hostId) throw new Error('登记主机失败')

    const p = await Api.post(`/api/v1/deploy/hosts/${hostId}/probe`, { via_devid: props.devid })
    if (!p || !p.ok) throw new Error((p && p.error) || '探测失败，检查凭据或网络')
    const arch = p.arch || ''
    const systemd = p.systemd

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
    jobPoll.start()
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
      if (j.status === 'ok') {
        ElMessage.success('已接入，稍等设备上线')
        emit('deployed')
      } else if (j.error) ElMessage.error(j.error)
    }
  } catch (e) {
    // 轮询失败不打断对话框，下一次再试
  }
}

onBeforeUnmount(stopPoll)
</script>

<style scoped>
.dd-via { margin-left: 10px; }
.dd-hint { font-size: 12px; margin-top: 2px; }
.dd-job { margin-top: 6px; border-top: 1px solid var(--el-border-color-lighter); padding-top: 10px; }
.dd-job-head { display: flex; align-items: center; gap: 10px; margin-bottom: 6px; }
.dd-log {
  margin: 0; padding: 8px 10px; font-size: 12px;
  line-height: 1.6; background: var(--el-fill-color-light); border-radius: 6px; white-space: pre-wrap;
}
.dd-err { margin-top: 8px; color: #ef4444; font-size: 12.5px; }
</style>

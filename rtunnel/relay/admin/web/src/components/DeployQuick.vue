<template>
  <div class="dq">
    <el-form ref="formRef" :model="form" :rules="rules" :label-width="compact ? '88px' : '104px'"
             class="dq-form" @submit.prevent>
      <el-form-item label="安装包">
        <el-radio-group v-model="form.variant" :size="compact ? 'small' : 'default'">
          <el-radio-button value="web">web</el-radio-button>
          <el-radio-button value="lite">lite</el-radio-button>
        </el-radio-group>
        <span v-if="!compact" class="muted unit">web 含设备本地页；取文件仓库该架构的最新包</span>
      </el-form-item>

      <el-form-item label="relay 地址" prop="server">
        <el-input v-model="form.server" placeholder="host:port，如 192.168.1.133:18443"
                  :class="compact ? 'w260' : 'w340'" />
        <span v-if="!compact" class="muted unit">写进设备的 --server，是数据面地址</span>
      </el-form-item>

      <el-form-item label="允许端口" prop="allow">
        <el-input v-model="form.allow" placeholder="22,8080 或留空"
                  :class="compact ? 'w260' : 'w340'" />
        <span v-if="!compact" class="muted unit">设备侧可被转发的端口，留空表示不开放</span>
      </el-form-item>

      <el-form-item label="令牌有效期">
        <el-select v-model="form.ttl_minutes" class="w160">
          <el-option :value="10" label="10 分钟" />
          <el-option :value="30" label="30 分钟" />
          <el-option :value="120" label="2 小时" />
          <el-option :value="1440" label="24 小时" />
        </el-select>
        <span v-if="!compact" class="muted unit">过期后命令失效，回这里重新生成</span>
      </el-form-item>

      <div class="dq-actions">
        <span v-if="!compact" class="muted">设备 ID 就是目标机的 MAC，同一条命令可以在多台机器上执行</span>
        <span class="spacer" />
        <el-button type="primary" :loading="busy" @click="genInstall">生成安装命令</el-button>
      </div>
    </el-form>

    <template v-if="result">
      <div v-if="!compact" class="dq-sec">
        <span class="dq-sec-no">2</span><span class="dq-sec-t">在目标机上执行</span>
      </div>
      <div class="cmdbox">
        <pre class="cmd mono">{{ result.command }}</pre>
        <div class="cmdact">
          <el-button size="small" @click="copyCmd">复制命令</el-button>
          <el-button size="small" link type="primary" @click="genInstall">重新生成</el-button>
        </div>
      </div>
      <div class="cmdmeta">
        <el-tag :type="qexpired ? 'danger' : 'success'" size="small">
          {{ qexpired ? '已过期' : '剩余 ' + qleft }}
        </el-tag>
        <span class="muted">变体 {{ result.variant }}</span>
        <span v-if="result.device_token" class="muted">设备令牌 {{ result.device_token }}</span>
        <span class="muted">到期 {{ time(result.expires_at_ms) }}</span>
      </div>
      <el-alert v-if="!compact" type="warning" :closable="false" show-icon class="ml0"
                title="临时令牌只能下载安装包，不能登录管理台；命令里带安装令牌和设备令牌（dtk），别贴到公开地方。" />
      <div v-else class="muted dq-tip">命令含临时令牌，别贴到公开地方。</div>
    </template>

    <div class="dq-dl">
      <div class="dq-dl-head">
        <span class="dq-dl-t">直接下载 agent</span>
        <span class="muted">600 秒内有效，只能下载一次；重新生成会作废上一条</span>
      </div>
      <div class="row">
        <el-select v-model="arch" :class="compact ? 'w140' : 'w160'">
          <el-option value="x86_64" label="x86_64" />
          <el-option value="aarch64" label="aarch64 / arm64" />
          <el-option value="armv7l" label="armv7l" />
        </el-select>
        <el-button :loading="dbusy" @click="genDownload">生成下载链接</el-button>
        <span class="muted">变体 {{ form.variant }}</span>
      </div>
      <template v-if="dresult">
        <div class="cmdbox">
          <pre class="cmd mono">{{ dlCommand }}</pre>
          <div class="cmdact">
            <el-button size="small" @click="copyDownload">复制命令</el-button>
            <el-button size="small" link type="primary" @click="copyDownloadUrl">只复制链接</el-button>
          </div>
        </div>
        <div class="cmdmeta">
          <el-tag :type="dexpired ? 'danger' : 'success'" size="small">
            {{ dexpired ? '已过期' : '剩余 ' + dleft }}
          </el-tag>
          <span class="muted">{{ dresult.filename }} · {{ fmtSize(dresult.size) }}</span>
          <span class="muted">下载一次后失效</span>
        </div>
      </template>
    </div>
  </div>
</template>

<script setup>
// 一键安装 + 一次性下载：部署页和仪表盘共用这一份。
// compact 只隐藏说明文字与分节标题，字段、校验、生成逻辑完全相同。
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Api } from '@/shared/api.js'
import { time } from '@/shared/utils.js'

defineProps({ compact: { type: Boolean, default: false } })

const form = reactive({
  variant: 'web',
  server: '',
  allow: '22',
  ttl_minutes: 30,
})

const rules = {
  server: [{ required: true, message: '填 relay 的 host:port', trigger: 'blur' }],
  allow: [{ pattern: /^[0-9,-]*$/, message: '只能填端口、逗号和 -', trigger: 'blur' }],
}

const formRef = ref(null)
const busy = ref(false)
const result = ref(null)
const qleft = ref('')
const qexpired = computed(() => !!result.value && Date.now() >= result.value.expires_at_ms)

const arch = ref('x86_64')
const dbusy = ref(false)
const dresult = ref(null)
const dleft = ref('')
const dexpired = computed(() => !!dresult.value && Date.now() >= dresult.value.expires_at_ms)
// 直接给可执行命令：URL 带 ?e=&s= 查询串，必须带引号，否则 shell 会把 & 当后台符
const dlCommand = computed(() => {
  const d = dresult.value
  if (!d) return ''
  return "curl -k '" + d.url + "' -o '" + d.filename + "'"
})

function defaultInstallServer() {
  return (location.hostname || '127.0.0.1') + ':18443'
}

function fmtLeft(ms) {
  const s = Math.max(0, Math.round(ms / 1000))
  const h = Math.floor(s / 3600)
  const m = Math.floor((s % 3600) / 60)
  const sec = s % 60
  if (h > 0) return h + ' 小时' + (m ? ' ' + m + ' 分' : '')
  if (m > 0) return m + ' 分' + (m < 10 && sec ? ' ' + sec + ' 秒' : '')
  return sec + ' 秒'
}

function fmtSize(n) {
  n = Number(n) || 0
  if (n >= 1048576) return (n / 1048576).toFixed(1) + ' MiB'
  if (n >= 1024) return Math.round(n / 1024) + ' KiB'
  return n + ' B'
}

function tick() {
  if (result.value) {
    const left = result.value.expires_at_ms - Date.now()
    qleft.value = left > 0 ? fmtLeft(left) : ''
  }
  if (dresult.value) {
    const left = dresult.value.expires_at_ms - Date.now()
    dleft.value = left > 0 ? fmtLeft(left) : ''
  }
}

async function genInstall() {
  const ok = await formRef.value.validate().catch(() => false)
  if (!ok) return
  busy.value = true
  try {
    result.value = await Api.post('/api/v1/deploy/install-token', {
      variant: form.variant,
      server: form.server.trim(),
      allow: form.allow.trim(),
      ttl_minutes: form.ttl_minutes,
    })
    tick()
    ElMessage.success('已生成，令牌 ' + fmtLeft(form.ttl_minutes * 60000) + '后失效')
  } catch (e) {
    ElMessage.error('生成失败：' + e.message)
  } finally {
    busy.value = false
  }
}

async function copyCmd() {
  const cmd = result.value && result.value.command
  if (!cmd) return
  try {
    await navigator.clipboard.writeText(cmd)
    ElMessage.success('命令已复制')
  } catch (e) {
    ElMessage.error('复制失败：' + e.message)
  }
}

async function genDownload() {
  dbusy.value = true
  try {
    dresult.value = await Api.post('/api/v1/deploy/agent-download', {
      variant: form.variant,
      arch: arch.value,
    })
    tick()
    try {
      await navigator.clipboard.writeText(dlCommand.value)
      ElMessage.success('已生成并复制下载命令，600 秒内有效且只能下载一次')
    } catch (e) {
      ElMessage.warning('已生成，浏览器未允许自动复制，请手动复制下方链接')
    }
  } catch (e) {
    ElMessage.error('生成失败：' + e.message)
  } finally {
    dbusy.value = false
  }
}

async function copyDownload() {
  if (!dlCommand.value) return
  try {
    await navigator.clipboard.writeText(dlCommand.value)
    ElMessage.success('下载命令已复制')
  } catch (e) {
    ElMessage.error('复制失败：' + e.message)
  }
}

async function copyDownloadUrl() {
  const url = dresult.value && dresult.value.url
  if (!url) return
  try {
    await navigator.clipboard.writeText(url)
    ElMessage.success('下载链接已复制')
  } catch (e) {
    ElMessage.error('复制失败：' + e.message)
  }
}

let timer = null
onMounted(() => {
  form.server = defaultInstallServer()
  timer = setInterval(tick, 1000)
})
onBeforeUnmount(() => {
  if (timer) clearInterval(timer)
})
</script>

<style scoped>
.dq-form { max-width: 940px; }
.row { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
.w140 { width: 140px; }
.w160 { width: 160px; }
.w260 { width: 260px; }
.w340 { width: 340px; }
.unit { margin-left: 10px; }
.ml0 { margin-left: 0; }
.dq-actions {
  display: flex;
  align-items: center;
  gap: 16px;
  margin-top: 14px;
  padding-top: 12px;
  border-top: 1px dashed var(--el-border-color-lighter);
}
.dq-sec {
  display: flex;
  align-items: center;
  gap: 8px;
  margin: 22px 0 12px;
  font-weight: 600;
  flex-wrap: wrap;
}
.dq-sec-t { white-space: nowrap; }
.dq-sec-no {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 20px;
  height: 20px;
  border-radius: 50%;
  background: var(--el-color-primary-light-9);
  color: var(--el-color-primary);
  font-size: 12px;
}
.cmdbox {
  display: flex;
  align-items: flex-start;
  gap: 12px;
  padding: 12px 14px;
  background: var(--el-fill-color-light);
  border-radius: 8px;
}
.cmd {
  flex: 1;
  margin: 0;
  font-size: 12.5px;
  line-height: 1.7;
  white-space: pre-wrap;
  word-break: break-all;
}
.cmdact { display: flex; flex-direction: column; gap: 6px; }
.cmdmeta { display: flex; align-items: center; gap: 12px; margin: 10px 0 14px; flex-wrap: wrap; }
.dq-tip { margin: -4px 0 12px; font-size: 12px; }
.dq-dl { margin-top: 20px; padding-top: 14px; border-top: 1px dashed var(--el-border-color-lighter); }
.dq-dl-head { display: flex; align-items: baseline; gap: 10px; flex-wrap: wrap; margin-bottom: 10px; }
.dq-dl-t { font-weight: 600; }
</style>

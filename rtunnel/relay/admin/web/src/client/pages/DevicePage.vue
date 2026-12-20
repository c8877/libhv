<template>
  <div class="page-stack">
    <el-alert
      v-if="info && info.error"
      class="last-error"
      type="error"
      :closable="false"
      show-icon
      :title="info.error"
    />

    <div class="panel dev-hero">
      <div class="hero-main">
        <div class="hero-title">
          <span class="mono devid-lg">{{ devid }}</span>
          <el-tag disable-transitions id="dev-online" :type="isOnline ? 'success' : 'info'" size="small" effect="light">
            {{ isOnline ? '在线' : '离线' }}
          </el-tag>
          <el-tag disable-transitions v-if="isSaved" size="small" effect="plain">已收藏</el-tag>
          <span v-if="displayName" class="hero-name">{{ displayName }}</span>
        </div>
        <div class="hero-sub muted">
          <span>{{ dev.board || dev.machine || '型号未知' }}</span>
          <span v-if="dev.kernel" class="mono">{{ dev.kernel }}</span>
          <span v-if="dev.version" class="mono">agent {{ dev.version }}</span>
          <span v-if="dev.ip || dev.last_ip" class="mono">{{ dev.ip || dev.last_ip }}</span>
          <span v-if="isOnline && dev.agent_uptime_sec">已运行 {{ fmtDuration(dev.agent_uptime_sec) }}</span>
          <span v-else-if="!isOnline && savedLastSeen">最近在线 {{ savedLastSeen }}</span>
        </div>
      </div>
      <div class="hero-acts">
        <el-button :icon="Refresh" :loading="loading" @click="load(true)">刷新</el-button>
        <el-button type="primary" :icon="Star" @click="saveDialog = true">
          {{ isSaved ? '编辑收藏' : '收藏设备' }}
        </el-button>
      </div>
    </div>

    <div class="dev-grid">
      <div class="panel">
        <div class="panel-head"><h2>设备信息</h2><span class="muted">来自 relay 的 agent sysinfo</span></div>
        <el-descriptions :column="narrow ? 1 : 2" size="small" border :label-width="narrow ? '76px' : '88px'">
          <el-descriptions-item label="型号">{{ text(dev.board) }}</el-descriptions-item>
          <el-descriptions-item label="架构"><span class="mono">{{ text(dev.machine || dev.arch) }}</span></el-descriptions-item>
          <el-descriptions-item label="内核"><span class="mono">{{ text(dev.kernel) }}</span></el-descriptions-item>
          <el-descriptions-item label="agent"><span class="mono">{{ text(dev.version) }}</span></el-descriptions-item>
          <el-descriptions-item label="CPU">{{ dev.cpu_cores ? dev.cpu_cores + ' 核' : '-' }}</el-descriptions-item>
          <el-descriptions-item label="内存">{{ dev.mem_total_kb ? fmtMem(dev.mem_total_kb) : '-' }}</el-descriptions-item>
          <el-descriptions-item label="IP"><span class="mono">{{ text(dev.ip || dev.last_ip) }}</span></el-descriptions-item>
          <el-descriptions-item label="连接时长">{{ isOnline ? fmtDuration(dev.connected_sec) : '-' }}</el-descriptions-item>
          <el-descriptions-item label="系统运行">{{ fmtDuration(dev.uptime_sec) }}</el-descriptions-item>
          <el-descriptions-item label="最近在线">{{ savedLastSeen || (isOnline ? '现在' : '-') }}</el-descriptions-item>
        </el-descriptions>
      </div>

      <div class="panel">
        <div class="panel-head"><h2>可用能力</h2><span class="muted">agent 与接入权限的交集</span></div>
        <div class="caps-block">
          <div class="caps-row">
            <span class="caps-label">端口</span>
            <div class="chips">
              <el-tag disable-transitions v-for="p in allowedPorts" :key="p" size="small" effect="plain">{{ p }}</el-tag>
              <span v-if="!allowedPorts.length" class="muted small">agent 未开放端口</span>
              <span v-if="acl.ports === '*'" class="muted small">（权限不限）</span>
            </div>
          </div>
          <div class="caps-row">
            <span class="caps-label">串口</span>
            <div class="chips">
              <el-tag disable-transitions v-for="t in ttyOptions" :key="t" size="small" type="warning" effect="plain">{{ t }}</el-tag>
              <span v-if="!ttyOptions.length" class="muted small">{{ ttyHint }}</span>
            </div>
          </div>
          <div class="caps-row">
            <span class="caps-label">其它</span>
            <div class="chips">
              <el-tag disable-transitions v-if="caps.shell && acl.shell" size="small" type="success" effect="plain">Shell</el-tag>
              <el-tag disable-transitions v-if="caps.file && acl.file > 0" size="small" type="info" effect="plain">
                文件 {{ acl.file >= 2 ? '读写' : '只读' }}
              </el-tag>
              <el-tag disable-transitions v-if="caps.ota" size="small" effect="plain">OTA</el-tag>
              <el-tag disable-transitions v-if="caps.exec" size="small" effect="plain">命令执行</el-tag>
              <el-tag disable-transitions v-if="caps.local_web" size="small" type="primary" effect="plain">本地页</el-tag>
              <span v-if="!hasAnyCap" class="muted small">agent 尚未上报能力</span>
            </div>
          </div>
          <div v-if="acl.ports && acl.ports !== '*'" class="muted small caps-note">
            接入权限端口：<span class="mono">{{ acl.ports }}</span>
          </div>
        </div>
      </div>
    </div>

    <div class="panel">
      <el-tabs v-model="tab">
        <el-tab-pane label="端口转发" name="forward">
          <div class="panel-head">
            <h2>本机映射到设备端口</h2>
            <span class="muted">监听在本机，流量经 relay 到设备</span>
          </div>
          <el-table :data="pagedForwards" size="small" class="w-full">
            <el-table-column prop="listen" label="本机监听" min-width="170">
              <template #default="{ row }"><span class="mono">{{ row.listen }}</span></template>
            </el-table-column>
            <el-table-column label="设备端口" width="110">
              <template #default="{ row }">{{ row.target }}</template>
            </el-table-column>
            <el-table-column label="状态" width="90">
              <template #default><el-tag disable-transitions size="small" type="success" effect="plain">监听中</el-tag></template>
            </el-table-column>
            <el-table-column label="" width="90" align="right">
              <template #default="{ row }">
                <el-button link type="danger" @click="removeForward(row)">删除</el-button>
              </template>
            </el-table-column>
            <template #empty><el-empty description="这台设备还没有本机映射" :image-size="50" /></template>
          </el-table>

          <div v-if="deviceForwards.length > per" class="list-pager">
            <el-pagination v-model:current-page="page" :page-size="per" :total="deviceForwards.length"
                           layout="prev, pager, next, total" background />
          </div>

          <el-form
            ref="fwdRef"
            :model="fwd"
            :rules="fwdRules"
            label-position="top"
            class="add-form"
            @submit.prevent
          >
            <div class="form-row">
              <el-form-item label="目标端口" prop="target">
                <el-select
                  v-model="fwd.target"
                  class="w160"
                  placeholder="设备端口"
                  filterable
                  allow-create
                  default-first-option
                  @change="fwd.target = Number(fwd.target) || 0"
                >
                  <el-option v-for="p in allowedPorts" :key="p" :value="p" :label="'端口 ' + p" />
                </el-select>
              </el-form-item>
              <el-form-item label="本机监听地址" prop="host">
                <el-input v-model="fwd.host" class="mono w140" placeholder="127.0.0.1" />
              </el-form-item>
              <el-form-item label="本机端口" prop="localPort">
                <el-input-number v-model="fwd.localPort" class="w120" :min="1" :max="65535" :controls="false" />
              </el-form-item>
              <el-form-item class="form-act">
                <el-button type="primary" :loading="fwdSaving" @click="addForward">添加映射</el-button>
              </el-form-item>
            </div>
          </el-form>
          <div class="muted hint">
            只有 agent 的 <span class="mono">--allow</span> 端口和你的权限组同时允许的端口才能连；
            当前可选 {{ allowedPorts.length }} 个。
          </div>
        </el-tab-pane>

        <el-tab-pane label="串口" name="tty">
          <TtyManager
            :status="status"
            :devid="devid"
            :device="dev"
            :prefill="ttyPrefill"
            @reload="emit('reload')"
            @opened="rememberTty"
          />
        </el-tab-pane>

        <el-tab-pane label="快捷入口" name="quick">
          <div class="quick-grid">
            <div class="quick-card">
              <div class="quick-head"><h3>SOCKS5</h3><el-tag disable-transitions size="small" :type="socksOn ? 'success' : 'info'" effect="plain">
                {{ socksOn ? '已启用' : '未启用' }}
              </el-tag></div>
              <div class="quick-body">
                <div class="muted small">支持 SOCKS5 的程序里把地址填成设备 ID：</div>
                <div class="quick-value mono" id="dev-socks">{{ devid }}:{{ socksPort }}</div>
                <div v-if="!socksOn" class="muted small">SOCKS5 未启用，可在「设置」里开启。</div>
              </div>
              <div class="quick-act">
                <el-button size="small" :icon="CopyDocument" :disabled="!socksOn" @click="copySocks">复制地址</el-button>
              </div>
            </div>

            <div class="quick-card">
              <div class="quick-head"><h3>设备本地页</h3>
                <el-tag disable-transitions v-if="localWebPort" size="small" type="success" effect="plain">:{{ localWebPort }}</el-tag>
                <el-tag disable-transitions v-else size="small" type="info" effect="plain">不可用</el-tag>
              </div>
              <div class="quick-body">
                <div v-if="localWebPort" class="muted small">
                  agent 内嵌页面监听 <span class="mono">127.0.0.1:{{ localWebPort }}</span>，
                  映射到本机后可在浏览器打开。
                </div>
                <div v-else class="muted small">该 agent 是 lite 包或未开启本地页。</div>
                <el-form v-if="localWebPort" ref="webFormRef" :model="webForm" :rules="webRules"
                         inline class="quick-inline" @submit.prevent>
                  <el-form-item label="本机端口" prop="port">
                    <el-input-number v-model="webForm.port" class="w120" :min="1" :max="65535" :controls="false" />
                  </el-form-item>
                </el-form>
              </div>
              <div class="quick-act">
                <el-button size="small" type="primary" plain :disabled="!localWebPort" @click="addWebForward">
                  映射到本机
                </el-button>
                <el-button v-if="webForward" size="small" link type="primary" @click="openLocalUrl">
                  打开 http://127.0.0.1:{{ webForm.port }}
                </el-button>
              </div>
            </div>
          </div>
        </el-tab-pane>
      </el-tabs>
    </div>

    <el-dialog v-model="saveDialog" title="收藏设备" width="460px">
      <el-form :model="saveForm" label-position="top" @submit.prevent>
        <el-form-item label="设备 ID"><el-input :model-value="devid" disabled class="mono" /></el-form-item>
        <el-form-item label="名称 / 备注名">
          <el-input v-model="saveForm.name" maxlength="64" show-word-limit placeholder="例如：产线 A 的网关" />
        </el-form-item>
        <el-form-item label="说明">
          <el-input v-model="saveForm.note" type="textarea" :rows="3" maxlength="512" show-word-limit />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="saveDialog = false">取消</el-button>
        <el-button type="primary" :loading="saveSaving" @click="saveDevice">保存到 client.db</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, reactive, ref, watch } from 'vue'
import { text } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { useVisiblePoll } from '@/shared/useVisiblePoll.js'
import { usePaged } from '@/shared/usePaged.js'
import { ElMessage, ElMessageBox } from 'element-plus'
import { CopyDocument, Refresh, Star } from '@element-plus/icons-vue'
import { api } from '../api.js'
import { portAllowed, ttyAllowed } from '../perm.js'
import TtyManager from '../components/TtyManager.vue'

const props = defineProps({
  devid: { type: String, required: true },
  status: { type: Object, default: null },
})
const emit = defineEmits(['back', 'reload'])

const info = ref(null)
const loading = ref(false)
const { isNarrow: narrow } = useBreakpoint()
const tab = ref('forward')
const saveDialog = ref(false)
const saveSaving = ref(false)
const saveForm = reactive({ name: '', note: '' })
const prefsApplied = ref(false)

const fwdRef = ref(null)
const fwdSaving = ref(false)

const fwd = reactive({ host: '127.0.0.1', localPort: 16022, target: 22 })
const webForm = reactive({ port: 18080 })
const webFormRef = ref(null)
const webRules = {
  port: [
    { required: true, message: '请填写本机端口', trigger: 'change' },
    { type: 'number', min: 1, max: 65535, message: '端口范围 1-65535', trigger: 'change' },
  ],
}

const detail = computed(() => (info.value && info.value.detail) || null)
const item = computed(() => (info.value && info.value.item) || null)
const savedDevice = computed(() => (info.value && info.value.saved_device) || null)
const isSaved = computed(() => !!(savedDevice.value && savedDevice.value.devid))
const isOnline = computed(() => {
  if (detail.value && typeof detail.value.online === 'boolean') return detail.value.online
  if (item.value && typeof item.value.online === 'boolean') return item.value.online
  return false
})
const dev = computed(() => detail.value || item.value || savedDevice.value || {})
const acl = computed(() => (dev.value && dev.value.acl) || {})
const caps = computed(() => (dev.value && dev.value.caps) || {})
const displayName = computed(() => (savedDevice.value && savedDevice.value.name) || '')
const savedLastSeen = computed(() => (savedDevice.value && savedDevice.value.last_seen) || '')

// 空列表有四种原因，别都说成「无串口能力」：agent 没开 allow_tty 时手填路径也打不开。
const ttyHint = computed(() => {
  if (!acl.value.tty) return '当前账号没有串口权限'
  if (!(caps.value.tty || []).length) return 'agent 未开放串口（配置 allow_tty）'
  return '权限组未包含该设备上的串口'
})

const ttyOptions = computed(() => {
  const list = caps.value.tty || []
  if (!acl.value.tty) return []
  if (acl.value.tty === '*') return list
  return list.filter((p) => ttyAllowed(acl.value.tty, p))
})

const allowedPorts = computed(() => {
  const list = caps.value.ports || []
  return list.filter((p) => portAllowed(acl.value.ports, p))
})

const hasAnyCap = computed(() => {
  const c = caps.value
  return !!(c.shell || c.file || c.ota || c.exec || c.local_web || c.nmap ||
    (c.ports && c.ports.length) || (c.tty && c.tty.length))
})

const forwardList = computed(() => (props.status && props.status.forwards) || [])
const deviceForwards = computed(() => forwardList.value.filter((f) => f.devid === props.devid))
const { page, per, rows: pagedForwards } = usePaged(deviceForwards, { per: 20 })

const ttyPrefill = computed(() => prefsOf())

const socksOn = computed(() => !!(props.status && props.status.socks && props.status.socks.enabled))
const socksPort = computed(() => (props.status && props.status.socks && props.status.socks.port) || 1080)

const localWebPort = computed(() => {
  const s = caps.value.local_web
  if (!s || typeof s !== 'string') return 0
  const i = s.lastIndexOf(':')
  const p = parseInt(i >= 0 ? s.slice(i + 1) : s, 10)
  return p > 0 && p < 65536 ? p : 0
})
const webForward = computed(() => {
  const port = Number(webForm.port) || 0
  return deviceForwards.value.find((f) => f.target === localWebPort.value && f.port === port) || null
})

const fwdRules = {
  host: [{ required: true, message: '请填写监听地址', trigger: 'blur' }],
  localPort: [
    { required: true, message: '请填写本机端口', trigger: 'change' },
    { type: 'number', min: 1, max: 65535, message: '端口范围 1-65535', trigger: 'change' },
  ],
  target: [
    { required: true, message: '请选择目标端口', trigger: 'change' },
    { type: 'number', min: 1, max: 65535, message: '端口范围 1-65535', trigger: 'change' },
  ],
}


function fmtDuration(sec) {
  const s = Math.max(0, Number(sec) || 0)
  if (!s) return '-'
  const d = Math.floor(s / 86400)
  const h = Math.floor((s % 86400) / 3600)
  const m = Math.floor((s % 3600) / 60)
  if (d) return d + ' 天 ' + h + ' 小时'
  if (h) return h + ' 小时 ' + m + ' 分'
  if (m) return m + ' 分'
  return s + ' 秒'
}

function fmtMem(kb) {
  const n = Number(kb) || 0
  if (n < 1024) return n + ' KB'
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' MB'
  return (n / 1024 / 1024).toFixed(2) + ' GB'
}

async function valid(formRef) {
  try {
    await formRef.value.validate()
    return true
  } catch (e) {
    return false
  }
}

async function load(manual = false) {
  if (manual) loading.value = true
  try {
    info.value = await api('device?devid=' + encodeURIComponent(props.devid))
    if (!prefsApplied.value && (detail.value || item.value || isSaved.value)) applyPrefs()
    saveForm.name = (savedDevice.value && savedDevice.value.name) || ''
    saveForm.note = (savedDevice.value && savedDevice.value.note) || ''
  } catch (e) {
    ElMessage.error(e.message || '读取设备失败')
  } finally {
    if (manual) loading.value = false
  }
}

function prefsOf() {
  const cands = [
    savedDevice.value && savedDevice.value.prefs,
    item.value && item.value.prefs,
  ]
  for (const p of cands) {
    if (p && typeof p === 'object' && Object.keys(p).length) return p
  }
  return {}
}

function applyPrefs() {
  const p = prefsOf()
  const ports = allowedPorts.value
  fwd.localPort = Number(p.forward_local_port) || fwd.localPort
  fwd.target = Number(p.forward_target_port) || ports[0] || fwd.target
  webForm.port = Number(p.web_local_port) || webForm.port
  prefsApplied.value = true
}

async function remember(prefs) {
  try {
    await api('devices', { method: 'POST', body: { action: 'prefs', devid: props.devid, prefs } })
  } catch (e) {
    // 参数记忆失败不影响本次操作
  }
}

async function saveDevice() {
  saveSaving.value = true
  try {
    await api('devices', {
      method: 'POST',
      body: { action: 'save', devid: props.devid, name: saveForm.name, note: saveForm.note },
    })
    ElMessage.success('已保存到 client.db')
    saveDialog.value = false
    await load()
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '保存失败')
  } finally {
    saveSaving.value = false
  }
}

async function addForward() {
  if (!(await valid(fwdRef))) return
  fwdSaving.value = true
  try {
    await api('forward', {
      method: 'POST',
      body: { listen: fwd.host.trim() + ':' + fwd.localPort, devid: props.devid, port: fwd.target },
    })
    await remember({
      forward_local_port: fwd.localPort,
      forward_target_port: fwd.target,
    })
    ElMessage.success('映射已添加')
    emit('reload')
    await load()
  } catch (e) {
    ElMessage.error(e.message || '添加失败')
  } finally {
    fwdSaving.value = false
  }
}

async function removeForward(row) {
  try {
    await ElMessageBox.confirm('删除监听 ' + row.listen + ' 的映射？已建立的连接不会中断。', '删除映射', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch (e) {
    return
  }
  try {
    await api('forward', { method: 'POST', body: { action: 'del', port: row.port } })
    ElMessage.success('已删除映射')
    emit('reload')
    await load()
  } catch (e) {
    ElMessage.error(e.message || '删除失败')
  }
}

async function rememberTty(p) {
  await remember({
    tty_path: p.path,
    tty_baud: p.baud,
    tty_data_bits: p.data_bits,
    tty_parity: p.parity,
    tty_stop_bits: p.stop_bits,
    tty_link: p.link,
  })
}

async function addWebForward() {
  const ok = await webFormRef.value.validate().catch(() => false)
  if (!ok) return
  const port = Number(webForm.port) || 0
  try {
    await api('forward', {
      method: 'POST',
      body: { listen: '127.0.0.1:' + port, devid: props.devid, port: localWebPort.value },
    })
    await remember({ web_local_port: port })
    ElMessage.success('本地页已映射到本机')
    emit('reload')
    await load()
  } catch (e) {
    ElMessage.error(e.message || '映射失败')
  }
}

function openLocalUrl() {
  window.open('http://127.0.0.1:' + webForm.port + '/', '_blank', 'noopener')
}

async function copySocks() {
  const v = props.devid + ':' + socksPort.value
  try {
    await navigator.clipboard.writeText(v)
    ElMessage.success('已复制 ' + v)
  } catch (e) {
    ElMessage.warning('复制失败，请手动复制：' + v)
  }
}

useVisiblePoll(load, 3000)
watch(() => props.devid, () => {
  prefsApplied.value = false
  info.value = null
  load()
})
</script>

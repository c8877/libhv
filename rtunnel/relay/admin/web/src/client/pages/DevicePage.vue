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
              <el-tag disable-transitions v-if="caps.svc && acl.svc" size="small" type="info" effect="plain">服务管理</el-tag>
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
          <el-table :data="deviceForwards" size="small" class="w-full">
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
            <template #empty>这台设备还没有本机映射</template>
          </el-table>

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
          <div v-if="ttyOpenHere" class="panel-head">
            <h2>串口已转发到本机</h2>
            <el-tag disable-transitions type="success" size="small">已打开</el-tag>
          </div>
          <template v-if="ttyOpenHere">
            <el-descriptions :column="narrow ? 1 : 2" size="small" border :label-width="narrow ? '76px' : '88px'">
              <el-descriptions-item label="设备串口"><span class="mono">{{ ttyInfo.path }}</span></el-descriptions-item>
              <el-descriptions-item label="参数">{{ ttyParamText }}</el-descriptions-item>
              <el-descriptions-item label="本地链接"><span class="mono">{{ ttyInfo.link }}</span></el-descriptions-item>
              <el-descriptions-item label="PTY"><span class="mono">{{ text(ttyInfo.pts) }}</span></el-descriptions-item>
            </el-descriptions>
            <div class="muted hint">任何串口工具打开上面的本地链接即可；关闭后链接会被删除。</div>
            <el-button class="tty-close" type="danger" plain @click="closeTty">关闭串口转发</el-button>
          </template>

          <template v-else>
            <el-form
              ref="ttyRef"
              :model="tty"
              :rules="ttyRules"
              label-position="top"
              class="add-form"
              @submit.prevent
            >
              <div class="form-row">
                <el-form-item label="设备串口" prop="path">
                  <el-select
                    v-model="tty.path"
                    class="mono w220"
                    placeholder="/dev/ttyS0"
                    filterable
                    allow-create
                    default-first-option
                  >
                    <el-option v-for="t in ttyOptions" :key="t" :value="t" :label="t" />
                  </el-select>
                </el-form-item>
                <el-form-item label="波特率" prop="baud">
                  <el-input-number v-model="tty.baud" class="w140" :min="300" :max="4000000" :step="100" />
                </el-form-item>
                <el-form-item label="数据位">
                  <el-select v-model="tty.dataBits" class="w90">
                    <el-option :value="8" label="8" />
                    <el-option :value="7" label="7" />
                    <el-option :value="6" label="6" />
                    <el-option :value="5" label="5" />
                  </el-select>
                </el-form-item>
                <el-form-item label="校验">
                  <el-select v-model="tty.parity" class="w90">
                    <el-option value="N" label="无" />
                    <el-option value="E" label="偶" />
                    <el-option value="O" label="奇" />
                  </el-select>
                </el-form-item>
                <el-form-item label="停止位">
                  <el-select v-model="tty.stopBits" class="w90">
                    <el-option :value="1" label="1" />
                    <el-option :value="2" label="2" />
                  </el-select>
                </el-form-item>
                <el-form-item label="本地链接" prop="link">
                  <el-input v-model="tty.link" class="mono w200" placeholder="/tmp/rtunnel-tty" />
                </el-form-item>
                <el-form-item class="form-act">
                  <el-button type="primary" :loading="ttySaving" @click="openTty">打开串口</el-button>
                </el-form-item>
              </div>
            </el-form>
            <div class="muted hint">工具里设置的波特率不会传到设备，实际参数以这里为准。关闭后重新打开会生成新的 PTY。</div>
          </template>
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
                <div v-if="localWebPort" class="quick-inline">
                  <span class="muted small">本机端口</span>
                  <el-input-number v-model="webLocalPort" class="w120" :min="1" :max="65535" :controls="false" />
                </div>
              </div>
              <div class="quick-act">
                <el-button size="small" type="primary" plain :disabled="!localWebPort" @click="addWebForward">
                  映射到本机
                </el-button>
                <el-button v-if="webForward" size="small" link type="primary" @click="openLocalUrl">
                  打开 http://127.0.0.1:{{ webLocalPort }}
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
import { computed, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { CopyDocument, Refresh, Star } from '@element-plus/icons-vue'
import { api } from '../api.js'

const props = defineProps({
  devid: { type: String, required: true },
  status: { type: Object, default: null },
})
const emit = defineEmits(['back', 'reload'])

const info = ref(null)
const loading = ref(false)
const narrow = ref(false)
const tab = ref('forward')
const saveDialog = ref(false)
const saveSaving = ref(false)
const saveForm = reactive({ name: '', note: '' })
const prefsApplied = ref(false)

const fwdRef = ref(null)
const ttyRef = ref(null)
const fwdSaving = ref(false)
const ttySaving = ref(false)

const fwd = reactive({ host: '127.0.0.1', localPort: 16022, target: 22 })
const tty = reactive({ path: '', baud: 115200, dataBits: 8, parity: 'N', stopBits: 1, link: '' })
const webLocalPort = ref(18080)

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
  return list.filter((p) => ttyPathAllowed(acl.value.tty, p))
})

const allowedPorts = computed(() => {
  const list = caps.value.ports || []
  return list.filter((p) => portAllowed(acl.value.ports, p))
})

const hasAnyCap = computed(() => {
  const c = caps.value
  return !!(c.shell || c.file || c.svc || c.ota || c.exec || c.local_web || c.nmap ||
    (c.ports && c.ports.length) || (c.tty && c.tty.length))
})

const forwardList = computed(() => (props.status && props.status.forwards) || [])
const deviceForwards = computed(() => forwardList.value.filter((f) => f.devid === props.devid))

const ttyInfo = computed(() => (props.status && props.status.tty) || null)
const ttyOpenHere = computed(() => !!(ttyInfo.value && ttyInfo.value.open && ttyInfo.value.devid === props.devid))
const ttyParamText = computed(() => {
  const t = ttyInfo.value
  if (!t) return '-'
  const par = t.parity === 1 ? 'E' : t.parity === 2 ? 'O' : 'N'
  return (t.baud || '-') + ' ' + (t.data_bits || 8) + par + (t.stop_bits || 1)
})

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
  const port = Number(webLocalPort.value) || 0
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
const ttyRules = {
  path: [{ required: true, message: '请选择或填写设备串口', trigger: 'blur' }],
  link: [{ required: true, message: '请填写本地链接', trigger: 'blur' }],
}

function text(v) {
  return v === undefined || v === null || v === '' ? '-' : String(v)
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

// 权限组的端口写法："22,8080,9000-9100,*"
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

function ttyPathAllowed(spec, path) {
  for (const part of String(spec || '').split(',')) {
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
  const list = ttyOptions.value
  tty.path = (typeof p.tty_path === 'string' && p.tty_path) || list[0] || ''
  tty.baud = Number(p.tty_baud) || tty.baud
  tty.dataBits = Number(p.tty_data_bits) || tty.dataBits
  tty.parity = p.tty_parity === 'E' || p.tty_parity === 'O' ? p.tty_parity : tty.parity
  tty.stopBits = Number(p.tty_stop_bits) === 2 ? 2 : tty.stopBits
  tty.link = (typeof p.tty_link === 'string' && p.tty_link) ||
    ('/tmp/rtunnel-' + String(props.devid).replace(/[^A-Za-z0-9._-]/g, '_') + '-tty')
  webLocalPort.value = Number(p.web_local_port) || webLocalPort.value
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

async function openTty() {
  if (!(await valid(ttyRef))) return
  ttySaving.value = true
  try {
    await api('tty', {
      method: 'POST',
      body: {
        devid: props.devid,
        path: tty.path.trim(),
        baud: tty.baud,
        data_bits: tty.dataBits,
        parity: tty.parity,
        stop_bits: tty.stopBits,
        link: tty.link.trim(),
      },
    })
    await remember({
      tty_path: tty.path.trim(),
      tty_baud: tty.baud,
      tty_data_bits: tty.dataBits,
      tty_parity: tty.parity,
      tty_stop_bits: tty.stopBits,
      tty_link: tty.link.trim(),
    })
    ElMessage.success('串口已转发到本机')
    emit('reload')
    await load()
  } catch (e) {
    ElMessage.error(e.message || '打开串口失败')
  } finally {
    ttySaving.value = false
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
    ElMessage.success('串口已关闭')
    emit('reload')
    await load()
  } catch (e) {
    ElMessage.error(e.message || '关闭失败')
  }
}

async function addWebForward() {
  const port = Number(webLocalPort.value) || 0
  if (!port) {
    ElMessage.warning('请填写本机端口')
    return
  }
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
  window.open('http://127.0.0.1:' + webLocalPort.value + '/', '_blank', 'noopener')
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
watch(() => props.devid, () => {
  prefsApplied.value = false
  info.value = null
  load()
})
</script>

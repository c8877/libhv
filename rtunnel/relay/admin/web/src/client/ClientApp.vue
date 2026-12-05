<template>
  <div class="client-shell">
    <header class="client-head">
      <div class="brand">
        <span>rtunnel-client</span>
        <span class="muted mono">{{ status ? status.version : '' }}</span>
      </div>
      <el-tag id="state" :type="chipType" effect="light">{{ stateText }}</el-tag>
      <span class="muted mono endpoint">{{ endpointText }}</span>
      <span class="spacer" />
      <el-button v-if="hasToken" link type="primary" @click="forgetToken">更换访问令牌</el-button>
    </header>

    <main class="client-main">
      <div v-if="needToken" class="panel token-panel">
        <div class="panel-head">
          <h2>访问令牌</h2>
        </div>
        <el-form :model="tokenForm" @submit.prevent>
          <div class="form-row">
            <el-form-item label="--web-token" class="grow">
              <el-input
                id="tokeninput"
                v-model="tokenForm.value"
                type="password"
                show-password
                autocomplete="off"
                placeholder="输入客户端启动时的令牌"
                @keyup.enter="saveToken"
              />
            </el-form-item>
            <el-form-item class="form-act">
              <el-button type="primary" @click="saveToken">保存</el-button>
            </el-form-item>
          </div>
        </el-form>
        <div class="muted hint">令牌只保存在本标签页的 sessionStorage，关闭后需要重新输入。</div>
      </div>

      <template v-else>
        <el-alert
          v-if="loadError"
          class="last-error"
          type="error"
          :closable="false"
          show-icon
          :title="'读取状态失败：' + loadError"
        />

        <el-tabs v-model="tab" class="client-tabs">
          <el-tab-pane label="概览" name="overview">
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
                      :placeholder="connTokenPlaceholder"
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
                      <el-switch
                        id="socks-enabled"
                        v-model="socksForm.enabled"
                        @change="socksDirty = true"
                      />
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
          </el-tab-pane>

          <el-tab-pane label="端口映射" name="forward">
            <div class="panel">
              <div class="panel-head">
                <h2>端口映射</h2>
                <span class="muted">本地监听 → 设备端口</span>
              </div>
              <el-table :data="forwards" size="small" class="w-full">
                <el-table-column prop="listen" label="监听" min-width="170" />
                <el-table-column prop="devid" label="设备" min-width="150" />
                <el-table-column prop="target" label="目标端口" width="100" />
                <el-table-column label="" width="90" align="right">
                  <template #default="{ row }">
                    <el-button link type="danger" @click="removeForward(row)">删除</el-button>
                  </template>
                </el-table-column>
                <template #empty>暂无映射</template>
              </el-table>

              <el-form ref="fwdRef" :model="fwdForm" :rules="fwdRules" label-position="top" class="add-form" @submit.prevent>
                <div class="form-row">
                  <el-form-item label="监听地址" prop="host">
                    <el-input v-model="fwdForm.host" class="mono w140" placeholder="127.0.0.1" />
                  </el-form-item>
                  <el-form-item label="监听端口" prop="listenPort">
                    <el-input-number v-model="fwdForm.listenPort" class="w120" :min="1" :max="65535" :controls="false" />
                  </el-form-item>
                  <el-form-item label="设备 ID" prop="devid">
                    <el-input v-model="fwdForm.devid" class="w180" placeholder="板子 devid" />
                  </el-form-item>
                  <el-form-item label="目标端口" prop="target">
                    <el-input-number v-model="fwdForm.target" class="w120" :min="1" :max="65535" :controls="false" />
                  </el-form-item>
                  <el-form-item class="form-act">
                    <el-button type="primary" :loading="fwdSaving" @click="addForward">添加</el-button>
                  </el-form-item>
                </div>
              </el-form>
              <div class="muted hint">运行时添加/删除只影响新的连接，已经建立的会话不会中断；最多 8 条。</div>
            </div>
          </el-tab-pane>

          <el-tab-pane label="串口" name="tty">
            <div v-if="tty && tty.open" class="panel">
              <div class="panel-head">
                <h2>串口转发</h2>
                <el-tag type="success" size="small">已打开</el-tag>
              </div>
              <el-descriptions :column="1" size="small" border>
                <el-descriptions-item label="设备">{{ text(tty.devid) }}</el-descriptions-item>
                <el-descriptions-item label="设备串口">
                  <span class="mono">{{ text(tty.path) }}</span>
                </el-descriptions-item>
                <el-descriptions-item label="本地链接">
                  <span class="mono">{{ text(tty.link) }}</span>
                </el-descriptions-item>
                <el-descriptions-item label="PTY">
                  <span class="mono">{{ text(tty.pts) }}</span>
                </el-descriptions-item>
                <el-descriptions-item label="参数">{{ ttyParam }}</el-descriptions-item>
              </el-descriptions>
              <div class="muted hint">任何按串口打开的工具都可以使用上面的本地链接；关闭后链接会被删除。</div>
              <el-button class="tty-close" type="danger" plain @click="closeTty">关闭串口转发</el-button>
            </div>

            <div v-else class="panel">
              <div class="panel-head">
                <h2>串口转发</h2>
                <span class="muted">未打开</span>
              </div>
              <el-form ref="ttyRef" :model="ttyForm" :rules="ttyRules" label-position="top" @submit.prevent>
                <div class="form-row">
                  <el-form-item label="设备 ID" prop="devid">
                    <el-input v-model="ttyForm.devid" class="w180" placeholder="板子 devid" />
                  </el-form-item>
                  <el-form-item label="设备串口" prop="path">
                    <el-input v-model="ttyForm.path" class="mono w200" placeholder="/dev/ttySTM1" />
                  </el-form-item>
                  <el-form-item label="波特率" prop="baud">
                    <el-input-number v-model="ttyForm.baud" class="w140" :min="300" :max="4000000" :step="100" />
                  </el-form-item>
                  <el-form-item label="数据位">
                    <el-select v-model="ttyForm.dataBits" class="w90">
                      <el-option :value="8" label="8" />
                      <el-option :value="7" label="7" />
                      <el-option :value="6" label="6" />
                      <el-option :value="5" label="5" />
                    </el-select>
                  </el-form-item>
                  <el-form-item label="校验">
                    <el-select v-model="ttyForm.parity" class="w90">
                      <el-option value="N" label="无" />
                      <el-option value="E" label="偶" />
                      <el-option value="O" label="奇" />
                    </el-select>
                  </el-form-item>
                  <el-form-item label="停止位">
                    <el-select v-model="ttyForm.stopBits" class="w90">
                      <el-option :value="1" label="1" />
                      <el-option :value="2" label="2" />
                    </el-select>
                  </el-form-item>
                  <el-form-item label="本地链接" prop="link">
                    <el-input v-model="ttyForm.link" class="mono w200" placeholder="/tmp/rtunnel-tty" />
                  </el-form-item>
                  <el-form-item class="form-act">
                    <el-button type="primary" :loading="ttySaving" @click="openTty">打开</el-button>
                  </el-form-item>
                </div>
              </el-form>
              <div class="muted hint">工具里设置的波特率不会传到设备，实际参数以这里为准。关闭后重新打开会生成新的 PTY。</div>
            </div>
          </el-tab-pane>

          <el-tab-pane label="会话" name="streams">
            <div class="grid-2">
              <div class="panel">
                <div class="panel-head"><h2>活动会话</h2><span class="muted">本地视角</span></div>
                <el-table :data="streams" size="small" class="w-full">
                  <el-table-column prop="sid" label="SID" width="80" />
                  <el-table-column label="类型" width="90">
                    <template #default="{ row }">
                      <el-tag size="small" effect="plain">{{ streamKind(row.kind) }}</el-tag>
                    </template>
                  </el-table-column>
                  <el-table-column prop="peer" label="对端" min-width="150" />
                  <el-table-column prop="state" label="状态" width="100" />
                  <el-table-column label="上行" width="100">
                    <template #default="{ row }">{{ fmtBytes(row.up) }}</template>
                  </el-table-column>
                  <el-table-column label="下行" width="100">
                    <template #default="{ row }">{{ fmtBytes(row.down) }}</template>
                  </el-table-column>
                  <template #empty>暂无会话</template>
                </el-table>
              </div>

              <div class="panel">
                <div class="panel-head"><h2>按需 agent</h2><span class="muted">--allow-shell</span></div>
                <el-table :data="children" size="small" class="w-full">
                  <el-table-column prop="devid" label="设备" min-width="150" />
                  <el-table-column prop="pid" label="PID" width="100" />
                  <el-table-column label="" width="90" align="right">
                    <template #default="{ row }">
                      <el-button link type="danger" @click="stopChild(row)">停止</el-button>
                    </template>
                  </el-table-column>
                  <template #empty>无</template>
                </el-table>
              </div>
            </div>
          </el-tab-pane>
        </el-tabs>
      </template>
    </main>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { api, getToken, setToken } from './api.js'

const tab = ref('overview')
const status = ref(null)
const needToken = ref(false)
const hasToken = ref(!!getToken())
const loadError = ref('')
const tokenForm = reactive({ value: '' })

const connRef = ref(null)
const fwdRef = ref(null)
const ttyRef = ref(null)
const connSaving = ref(false)
const socksSaving = ref(false)
const fwdSaving = ref(false)
const ttySaving = ref(false)

// 用户改过、还没保存的表单不能被 2s 轮询覆盖；保存成功后再用后端值回填。
const connDirty = ref(false)
const socksDirty = ref(false)

const connForm = reactive({ server: '', port: 18443, token: '' })
const socksForm = reactive({ enabled: false, host: '127.0.0.1', port: 1080 })
const fwdForm = reactive({ host: '127.0.0.1', listenPort: 16022, devid: '', target: 22 })
const ttyForm = reactive({
  devid: '',
  path: '/dev/ttySTM1',
  baud: 115200,
  dataBits: 8,
  parity: 'N',
  stopBits: 1,
  link: '/tmp/rtunnel-tty',
})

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

const devidRule = { pattern: /^[A-Za-z0-9._-]+$/, message: '只能包含字母、数字、点、下划线、短横线', trigger: 'blur' }
const fwdRules = {
  host: [{ required: true, message: '请填写监听地址', trigger: 'blur' }],
  listenPort: [{ required: true, message: '请填写监听端口', trigger: 'change' }],
  devid: [{ required: true, message: '请填写设备 ID', trigger: 'blur' }, devidRule],
  target: [{ required: true, message: '请填写目标端口', trigger: 'change' }],
}
const ttyRules = {
  devid: [{ required: true, message: '请填写设备 ID', trigger: 'blur' }, devidRule],
  path: [{ required: true, message: '请填写设备串口', trigger: 'blur' }],
  link: [{ required: true, message: '请填写本地链接', trigger: 'blur' }],
}

const online = computed(() => !!(status.value && status.value.online))
const forwards = computed(() => (status.value && status.value.forwards) || [])
const streams = computed(() => (status.value && status.value.streams) || [])
const children = computed(() => (status.value && status.value.children) || [])
const tty = computed(() => (status.value && status.value.tty) || null)

const stateText = computed(() => {
  const d = status.value
  if (!d) return '正在读取状态'
  if (!d.auth_configured) return '未配置令牌'
  if (!d.server && !(d.endpoints && d.endpoints.length)) return '未配置 relay 地址'
  return d.online ? '已连接 relay' : (d.state === 'authing' ? '认证中' : '等待重连')
})
const chipType = computed(() => {
  const d = status.value
  if (!d) return 'info'
  if (d.online) return 'success'
  if (!d.auth_configured || (!d.server && !(d.endpoints && d.endpoints.length))) return 'danger'
  return 'warning'
})
const endpointText = computed(() => {
  const d = status.value
  if (!d) return ''
  return d.endpoint || (d.endpoints && d.endpoints[0]) || ''
})
const endpointsText = computed(() => {
  const d = status.value
  return d && d.endpoints && d.endpoints.length ? d.endpoints.join('  ·  ') : '-'
})
const lastError = computed(() => {
  const d = status.value
  return d && !d.online ? (d.last_error || '') : ''
})
const connTokenPlaceholder = computed(() => {
  return status.value && status.value.auth_configured ? '已配置，留空保持不变' : 'rtk-...'
})
const socksHint = computed(() => {
  const d = status.value
  if (d && d.socks && d.socks.uds) {
    return '当前使用 Unix Socket: ' + d.socks.uds + '（应用后切换到 TCP）'
  }
  return '非回环监听需要谨慎；SOCKS5 地址就是设备 devid，域名不解析。'
})
const ttyParam = computed(() => {
  const t = tty.value
  if (!t) return '-'
  const par = t.parity === 1 ? 'E' : t.parity === 2 ? 'O' : 'N'
  return (t.baud || '-') + ' ' + (t.data_bits || 8) + par + (t.stop_bits || 1)
})

function text(v) {
  return v === undefined || v === null || v === '' ? '-' : String(v)
}

function fmtBytes(n) {
  n = Number(n) || 0
  if (n < 1024) return n + ' B'
  if (n < 1048576) return (n / 1024).toFixed(1) + ' KB'
  if (n < 1073741824) return (n / 1048576).toFixed(1) + ' MB'
  return (n / 1073741824).toFixed(2) + ' GB'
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

function streamKind(kind) {
  if (kind === 'tty') return '串口'
  if (kind === 'forward') return '映射'
  return 'SOCKS5'
}

function applyStatus(d) {
  status.value = d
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
}

let timer = null

function stopPoll() {
  if (timer) {
    clearInterval(timer)
    timer = null
  }
}

async function load() {
  try {
    applyStatus(await api('status'))
    loadError.value = ''
  } catch (e) {
    if (e.status === 401) {
      needToken.value = true
      hasToken.value = false
      stopPoll()
    } else {
      loadError.value = e.message || '请求失败'
    }
  }
}

function startPoll() {
  stopPoll()
  if (!getToken()) {
    needToken.value = true
    hasToken.value = false
    return
  }
  needToken.value = false
  hasToken.value = true
  load()
  timer = setInterval(() => {
    if (!document.hidden) load()
  }, 2000)
}

async function saveToken() {
  const t = tokenForm.value.trim()
  if (!t) {
    ElMessage.warning('请输入访问令牌')
    return
  }
  setToken(t)
  hasToken.value = true
  try {
    applyStatus(await api('status'))
    needToken.value = false
    tokenForm.value = ''
    startPoll()
  } catch (e) {
    if (e.status === 401) {
      setToken('')
      hasToken.value = false
      needToken.value = true
      ElMessage.error('访问令牌无效')
    } else {
      // 网络/服务错误不代表令牌错，保留令牌并让轮询继续重试
      hasToken.value = true
      needToken.value = false
      loadError.value = e.message
      startPoll()
    }
  }
}

function forgetToken() {
  setToken('')
  hasToken.value = false
  stopPoll()
  status.value = null
  needToken.value = true
}

async function valid(formRef) {
  try {
    await formRef.value.validate()
    return true
  } catch (e) {
    return false
  }
}

function fail(e) {
  if (e && e.status === 401) {
    needToken.value = true
    hasToken.value = false
    stopPoll()
    return
  }
  ElMessage.error((e && e.message) || '操作失败')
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
    await load()
  } catch (e) {
    fail(e)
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
    await load()
  } catch (e) {
    fail(e)
  } finally {
    socksSaving.value = false
  }
}

async function addForward() {
  if (!(await valid(fwdRef))) return
  fwdSaving.value = true
  try {
    const r = await api('forward', {
      method: 'POST',
      body: {
        listen: fwdForm.host.trim() + ':' + fwdForm.listenPort,
        devid: fwdForm.devid.trim(),
        port: fwdForm.target,
      },
    })
    if (r.warning) ElMessage.warning(r.warning)
    else ElMessage.success('映射已添加')
    fwdForm.devid = ''
    fwdForm.target = 22
    await load()
  } catch (e) {
    fail(e)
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
    await load()
  } catch (e) {
    fail(e)
  }
}

async function openTty() {
  if (!(await valid(ttyRef))) return
  ttySaving.value = true
  try {
    await api('tty', {
      method: 'POST',
      body: {
        devid: ttyForm.devid.trim(),
        path: ttyForm.path.trim(),
        baud: ttyForm.baud,
        data_bits: ttyForm.dataBits,
        parity: ttyForm.parity,
        stop_bits: ttyForm.stopBits,
        link: ttyForm.link.trim(),
      },
    })
    ElMessage.success('串口转发已打开')
    await load()
  } catch (e) {
    fail(e)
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
    ElMessage.success('串口转发已关闭')
    await load()
  } catch (e) {
    fail(e)
  }
}

async function stopChild(row) {
  try {
    await ElMessageBox.confirm('停止设备 ' + row.devid + ' 的按需 agent？', '停止按需 agent', {
      type: 'warning', confirmButtonText: '停止', cancelButtonText: '取消',
    })
  } catch (e) {
    return
  }
  try {
    await api('child', { method: 'POST', body: { devid: row.devid } })
    ElMessage.success('已发送停止信号')
    await load()
  } catch (e) {
    fail(e)
  }
}

onMounted(() => {
  hasToken.value = !!getToken()
  startPoll()
})

onBeforeUnmount(stopPoll)
</script>

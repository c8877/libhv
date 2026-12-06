<template>
  <div class="client-shell">
    <template v-if="needToken">
      <header class="client-head">
        <div class="brand"><span class="mark">◈</span><span>rtunnel-client</span></div>
      </header>
      <main class="client-main token-main">
        <div class="panel token-panel">
          <div class="panel-head"><h2>访问令牌</h2></div>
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
      </main>
    </template>

    <template v-else>
      <aside class="app-side">
        <el-button class="brand" text title="回到设备列表" @click="go('devices')">
          <span class="mark">◈</span>
          <span class="bname">rtunnel</span>
          <span class="bsub">client</span>
        </el-button>
        <el-menu :default-active="activeMenu" class="side-menu" @select="go">
          <el-menu-item index="devices">
            <el-icon><Monitor /></el-icon><span>设备</span>
          </el-menu-item>
          <el-menu-item index="forwards">
            <el-icon><Connection /></el-icon><span>端口映射</span>
          </el-menu-item>
          <el-menu-item index="tty">
            <el-icon><Link /></el-icon><span>串口</span>
          </el-menu-item>
          <el-menu-item index="sessions">
            <el-icon><DataLine /></el-icon><span>会话</span>
          </el-menu-item>
          <el-menu-item index="settings">
            <el-icon><Setting /></el-icon><span>设置</span>
          </el-menu-item>
        </el-menu>
        <div class="side-foot">
          <el-tag disable-transitions id="state" :type="chipType" effect="light" size="small">{{ stateText }}</el-tag>
          <div class="mono side-endpoint" :title="endpointText">{{ endpointText || '未连接' }}</div>
          <div v-if="status" class="muted side-meta">
            账号 {{ text(status.user) }} · {{ fmtUptime(status.uptime) }}
          </div>
        </div>
      </aside>

      <section class="app-body">
        <header class="app-head">
          <el-button v-if="page === 'device'" text class="head-back" aria-label="返回设备列表" @click="go('devices')">
            <el-icon><ArrowLeft /></el-icon>
          </el-button>
          <h1 class="page-title">{{ pageTitle }}</h1>
          <span v-if="page === 'device' && devid" class="mono crumb-devid">{{ devid }}</span>
          <el-tag disable-transitions class="head-state" :type="chipType" effect="light" size="small">{{ stateText }}</el-tag>
          <el-tag disable-transitions v-if="status && !status.online" type="warning" size="small" effect="plain">relay 未连接</el-tag>
          <span class="spacer" />
          <el-button v-if="hasToken" link type="primary" @click="forgetToken">更换访问令牌</el-button>
        </header>

        <el-alert
          v-if="loadError"
          class="last-error page-alert"
          type="error"
          :closable="false"
          show-icon
          :title="'读取状态失败：' + loadError"
        />

        <main class="app-main">
          <DevicesPage v-if="page === 'devices'" :status="status" @open="openDevice" @settings="go('settings')" />
          <DevicePage
            v-else-if="page === 'device'"
            :devid="devid"
            :status="status"
            @back="go('devices')"
            @reload="load"
          />
          <ForwardsPage v-else-if="page === 'forwards'" :status="status" @reload="load" @open="openDevice" />
          <TtyPage v-else-if="page === 'tty'" :status="status" @reload="load" @open="openDevice" />
          <SessionsPage v-else-if="page === 'sessions'" :status="status" @reload="load" />
          <SettingsPage v-else-if="page === 'settings'" :status="status" @reload="load" />
        </main>
      </section>
    </template>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { ArrowLeft, Connection, DataLine, Link, Monitor, Setting } from '@element-plus/icons-vue'
import { api, getToken, setToken } from './api.js'
import DevicesPage from './pages/DevicesPage.vue'
import DevicePage from './pages/DevicePage.vue'
import ForwardsPage from './pages/ForwardsPage.vue'
import TtyPage from './pages/TtyPage.vue'
import SessionsPage from './pages/SessionsPage.vue'
import SettingsPage from './pages/SettingsPage.vue'

const page = ref('devices')
const devid = ref('')
const status = ref(null)
const needToken = ref(!getToken())
const hasToken = ref(!!getToken())
const loadError = ref('')
const tokenForm = reactive({ value: '' })

const titles = {
  devices: '设备',
  device: '设备详情',
  forwards: '端口映射',
  tty: '串口转发',
  sessions: '会话',
  settings: '设置',
}
const pageTitle = computed(() => titles[page.value] || '')
const activeMenu = computed(() => (page.value === 'device' ? 'devices' : page.value))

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

function go(key) {
  if (key === 'device') return
  page.value = key
  devid.value = ''
}

function openDevice(d) {
  devid.value = d
  page.value = 'device'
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
    status.value = await api('status')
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
    status.value = await api('status')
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
  page.value = 'devices'
  needToken.value = true
}

onMounted(() => {
  hasToken.value = !!getToken()
  startPoll()
})

onBeforeUnmount(stopPoll)
</script>

<template>
  <div class="layout">
    <!-- 键盘用户先跳过 30 项菜单；聚焦时才出现 -->
    <a class="skip" href="#main" @click.prevent="focusMain">跳到主内容</a>
    <aside class="side">
      <NavMenu ref="deskNav" :items="items" :active="active" :initial-open="initialOpen"
               :title="title" :ov="ov" />
    </aside>

    <el-drawer v-model="navOpen" direction="ltr" :with-header="false" size="232px" class="nav-drawer">
      <NavMenu ref="drawerNav" :items="items" :active="active" :initial-open="initialOpen"
               :title="title" :ov="ov" />
    </el-drawer>

    <div class="main">
      <header class="topbar">
        <el-button text class="hamburger" aria-label="菜单" @click="navOpen = !navOpen">
          <el-icon :size="18"><Fold /></el-icon>
        </el-button>
        <!-- 手机上没有侧栏，把品牌放到页头；点它回首页 -->
        <router-link class="brand-mini" to="/" title="回到首页" aria-label="回到首页">
          <span class="mark">◈</span>
          <span class="bname">{{ title }}</span>
        </router-link>
        <span class="crumb">{{ crumb }}</span>
        <!-- 搜页面 / 设备 / 页签 / 动作；键盘 Ctrl(⌘)+K 同效 -->
        <el-button class="search-btn" text aria-label="搜索（Ctrl+K）" @click="openCommand">
          <el-icon :size="15"><Search /></el-icon>
          <span class="sb-text">搜索</span>
          <kbd class="sb-kbd">{{ hotkey }}</kbd>
        </el-button>
        <span class="spacer" />
        <router-link v-if="hasUpdate" class="update-chip" to="/relay-update"
                     :title="'当前 v' + (relayUpdate.data.version || '') + '，仓库最新 v' + relayUpdate.data.latest + '，点击查看升级'">
          <el-tag type="warning" size="small" effect="plain">新版本 v{{ relayUpdate.data.latest }}</el-tag>
        </router-link>
        <span v-if="ov" class="relay-info">v{{ ov.version }} · uptime {{ duration(ov.uptime_ms) }}</span>

        <el-popover ref="themePop" placement="bottom-end" :width="248" trigger="click">
          <template #reference>
            <el-button circle text class="icon-btn" aria-label="主题">
              <el-icon :size="17"><Sunny v-if="mode !== 'dark'" /><Moon v-else /></el-icon>
            </el-button>
          </template>
          <div class="theme-box">
            <div class="theme-modes">
              <el-button v-for="m in modes" :key="m.key" size="small"
                         :type="mode === m.key ? 'primary' : 'default'"
                         :plain="mode !== m.key" @click="setMode(m.key)">{{ m.label }}</el-button>
            </div>
            <div class="swatches">
              <el-button v-for="c in swatches" :key="c" class="swatch" circle
                         :style="{ background: c }"
                         :class="{ on: mode === 'color' && color === c }"
                         :aria-label="'主题色 ' + c"
                         :aria-pressed="mode === 'color' && color === c"
                         @click="setColor(c)" />
            </div>
            <div class="custom">
              <span>自定义</span>
              <el-color-picker v-model="color" size="small" @change="setColor" />
            </div>
          </div>
        </el-popover>

        <el-dropdown trigger="click" @command="onUserCommand">
          <span class="user" tabindex="0" aria-haspopup="menu" aria-label="账号菜单">
            <span class="avatar" :style="{ background: avatarColor(name) }">{{ initial }}</span>
            <span class="uname">{{ name }}</span>
            <el-icon class="caret"><ArrowDown /></el-icon>
          </span>
          <template #dropdown>
            <el-dropdown-menu>
              <el-dropdown-item disabled>
                <div class="who">
                  <b>{{ name }}</b>
                  <span>{{ roleName }}</span>
                </div>
              </el-dropdown-item>
              <el-dropdown-item command="profile" divided>个人设置</el-dropdown-item>
              <el-dropdown-item command="logout">退出登录</el-dropdown-item>
            </el-dropdown-menu>
          </template>
        </el-dropdown>
      </header>

      <ConnBar />

      <main id="main" class="page" tabindex="-1">
        <router-view />
      </main>

      <CommandPalette />

      <!-- 手机上高频四页放底部：汉堡菜单里点两下太绕 -->
      <nav class="tabbar">
        <router-link v-for="t in tabs" :key="t.path" :to="t.path" class="tab"
                     :class="{ on: tabActive(t.path) }">
          <el-icon :size="18"><component :is="iconOf(t.icon)" /></el-icon>
          <span>{{ t.label }}</span>
        </router-link>
      </nav>
    </div>
  </div>
</template>

<script setup>
import { computed, nextTick, onMounted, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { Api } from '@/shared/api.js'
import {
  auth, avatarColor, logout, roleOf, ROLE_NAMES, saveTheme, siteTitle, overview, can, relayUpdate,
} from '@/shared/store.js'
import { navFor } from '@/shared/nav.js'
import { iconOf } from '@/shared/icons.js'
import NavMenu from '@/components/NavMenu.vue'
import CommandPalette from '@/components/CommandPalette.vue'
import ConnBar from '@/components/ConnBar.vue'
import { usePolling } from '@/shared/usePolling.js'
import { duration } from '@/shared/utils.js'

const route = useRoute()
const router = useRouter()
const navOpen = ref(false)
const hotkey = /Mac|iPhone|iPad/i.test(navigator.platform || '') ? '⌘K' : 'Ctrl K'
function openCommand() {
  window.dispatchEvent(new Event('rt-command'))
}
const themePop = ref(null)
const deskNav = ref(null)
const drawerNav = ref(null)
const ov = ref(overview.data)

const items = computed(() => navFor(can))
const hasUpdate = computed(() => !!(can('system.update') && relayUpdate.data &&
  relayUpdate.data.update_available && relayUpdate.data.latest))

// 跳到主内容：hash 路由下改 location.hash 会跳页，这里直接聚焦 <main>
function focusMain() {
  const el = document.getElementById('main')
  if (el) el.focus()
}

// 手机底部导航：只放最常用的几页，按权限过滤；没有的就不占位
const tabs = computed(() => [
  { path: '/', icon: 'Odometer', label: '仪表盘', show: can('device.view') },
  { path: '/agents', icon: 'Monitor', label: '设备', show: can('device.view') },
  { path: '/assistant', icon: 'ChatDotRound', label: '助手', show: can('ai.chat') },
  { path: '/alerts', icon: 'Bell', label: '告警', show: can('alert.read') },
  { path: '/profile', icon: 'Avatar', label: '我的', show: true },
].filter((t) => t.show))
const tabActive = (path) => (path === '/' ? route.path === '/' : route.path.startsWith(path))
const active = computed(() => route.path)
const activeGroup = computed(() => {
  const p = route.path
  for (const g of items.value) {
    if (g.flat) continue   // 顶级入口没有可展开的分组
    if (g.items.some((n) => p === n.path || p.startsWith(n.path + '/'))) return g.key
  }
  return ''
})
// 只在首次挂载时生效；之后靠 watch 调 menuRef.open()
const initialOpen = activeGroup.value ? [activeGroup.value] : []
const crumb = computed(() => route.meta.title || '')
const titleOf = (path) => router.resolve(path).meta.title || path
const title = computed(() => siteTitle())
const name = computed(() => (auth.me && (auth.me.display_name || auth.me.username)) || '—')
const initial = computed(() => String(name.value).slice(0, 1).toUpperCase())
const roleName = computed(() => ROLE_NAMES[roleOf()] || roleOf())

const modes = [
  { key: 'light', label: '浅色' },
  { key: 'dark', label: '深色' },
  { key: 'color', label: '纯色' },
]
const swatches = ['#3b82f6', '#57ab5a', '#f5a623', '#e5534b', '#b083f0', '#39c5cf', '#d4a72c']
const mode = ref('light')
const color = ref('#3b82f6')

watch(() => route.path, async () => {
  navOpen.value = false
  const g = activeGroup.value
  if (!g) return
  await nextTick()
  if (deskNav.value) deskNav.value.openGroup(g)   // unique-opened 会自动收起其它组
})

watch(navOpen, async (v) => {
  if (!v) return
  await nextTick()
  if (drawerNav.value) drawerNav.value.openGroup(activeGroup.value)
})

function syncTheme() {
  const p = auth.profile || {}
  mode.value = p.theme === 'dark' || p.theme === 'color' ? p.theme : 'light'
  color.value = p.theme_color || '#3b82f6'
}

function setMode(m) {
  mode.value = m
  saveTheme({ theme: m, theme_color: color.value }, m, m === 'color' ? color.value : '')
  themePop.value && themePop.value.hide()
}

function setColor(c) {
  if (!c) return
  color.value = c
  mode.value = 'color'
  saveTheme({ theme: 'color', theme_color: c }, 'color', c)
  themePop.value && themePop.value.hide()
}

async function onUserCommand(cmd) {
  if (cmd === 'profile') router.push('/profile')
  if (cmd === 'logout') {
    await logout()
    ElMessage.success('已退出登录')
    router.replace('/login')
  }
}

async function pullOverview() {
  overview.data = await Api.get('/api/v1/overview')
  ov.value = overview.data
}

// 概览只用于页头版本/在线数，失败时保留旧值，由 ConnBar 提示连接异常
usePolling(pullOverview, { interval: 15000, backoffMax: 60000 })

// 有新版本时在侧栏/顶栏/概览提示；没有 system.update 权限完全不请求
async function pullRelayUpdate() {
  if (!can('system.update')) {
    relayUpdate.data = null
    return
  }
  relayUpdate.data = await Api.get('/api/v1/relay/self-update')
}
usePolling(pullRelayUpdate, { interval: 60000, backoffMax: 300000 })

onMounted(() => {
  syncTheme()
})
</script>

<style scoped>
.layout {
  display: flex;
  height: 100vh;
  overflow: hidden;
  background: var(--el-bg-color-page);
}
.side {
  width: var(--app-nav-width);
  flex: none;
  display: flex;
  flex-direction: column;
  background: linear-gradient(180deg, #141b2b 0%, #0f1420 100%);
  border-right: 1px solid rgba(255, 255, 255, 0.05);
}
html.dark .side {
  background: linear-gradient(180deg, #0b0f17 0%, #080b11 100%);
}
.main { flex: 1; min-width: 0; display: flex; flex-direction: column; height: 100vh; --tabbar-h: 0px; }
.topbar {
  display: flex;
  align-items: center;
  gap: 10px;
  height: 64px;
  flex: none;
  padding: 0 24px;
  background: var(--el-bg-color);
  border-bottom: 1px solid var(--el-border-color-lighter);
}
.hamburger { display: none; }
.brand-mini {
  display: none;
  align-items: center;
  gap: 8px;
  text-decoration: none;
  color: inherit;
  flex: none;
}
.brand-mini .mark {
  width: 26px;
  height: 26px;
  display: inline-flex;
  align-items: center;
  justify-content: center;
  border-radius: 8px;
  color: #fff;
  font-size: 14px;
  background: linear-gradient(135deg, var(--el-color-primary), color-mix(in srgb, var(--el-color-primary) 55%, #7c3aed));
}
.brand-mini .bname {
  font-size: 15px;
  font-weight: 650;
  max-width: 130px;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.crumb { font-size: 16px; font-weight: 650; letter-spacing: 0.01em; }
.spacer { flex: 1; }
.relay-info {
  padding: 3px 10px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 999px;
  background: var(--el-fill-color-light);
  font-size: 11.5px;
  color: var(--el-text-color-secondary);
  white-space: nowrap;
  font-variant-numeric: tabular-nums;
}
.icon-btn { color: var(--el-text-color-regular); }
.update-chip { flex: none; text-decoration: none; display: inline-flex; align-items: center; }
.update-chip .el-tag { cursor: pointer; }
.search-btn {
  flex: none;
  gap: 7px;
  height: 32px;
  padding: 0 10px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 8px;
  background: var(--el-fill-color-light);
  color: var(--el-text-color-secondary);
  font-size: 12.5px;
  font-weight: 400;
}
.search-btn:hover { border-color: var(--el-border-color); color: var(--el-text-color-regular); }
.sb-kbd {
  font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
  font-size: 10.5px;
  padding: 1px 5px;
  border-radius: 4px;
  border: 1px solid var(--el-border-color-lighter);
  background: var(--el-bg-color);
  color: var(--el-text-color-secondary);
}
.skip {
  position: fixed; left: 12px; top: 8px; z-index: 4000;
  padding: 8px 14px; border-radius: 8px;
  background: var(--el-bg-color-overlay); color: var(--el-text-color-primary);
  box-shadow: var(--app-shadow); font-size: 13px;
  transform: translateY(-160%); transition: transform .12s;
}
.skip:focus { transform: translateY(0); outline: 2px solid var(--el-color-primary); }
.user {
  display: inline-flex; align-items: center; gap: 8px; cursor: pointer;
  border-radius: 8px; padding: 2px 4px;
}
.user:focus-visible { outline: 2px solid var(--el-color-primary); outline-offset: 2px; }
.avatar {
  width: 30px;
  height: 30px;
  border-radius: 50%;
  color: #fff;
  font-size: 12px;
  font-weight: 600;
  display: inline-flex;
  align-items: center;
  justify-content: center;
  box-shadow: 0 0 0 3px var(--el-fill-color-light);
}
.uname { font-size: 13px; max-width: 140px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.caret { color: var(--el-text-color-secondary); }
.who { display: flex; flex-direction: column; line-height: 1.5; }
.who span { font-size: 12px; color: var(--el-text-color-secondary); }
.page { --page-pad: 24px; flex: 1; padding: var(--page-pad); min-width: 0; overflow-y: auto; }
.page:has(> .ide-focus-mode) { container-type: size; display: flex; flex-direction: column; min-height: 0; overflow-y: auto; overflow-x: hidden; }

.tabbar { display: none; }

.theme-box { display: flex; flex-direction: column; gap: 12px; }
.theme-modes {
  display: flex;
  gap: 4px;
  padding: 3px;
  border-radius: 9px;
  background: var(--el-fill-color-light);
}
.theme-modes .el-button { flex: 1; }
.swatches { display: flex; gap: 9px; }
.swatch {
  width: 22px; height: 22px; min-width: 22px; padding: 0;
  border: 2px solid transparent;
  box-shadow: 0 0 0 1px var(--el-border-color-darker) inset;
}
.swatch :deep(span) { display: none; }
.swatch.on {
  border-color: var(--el-bg-color) !important;
  box-shadow: 0 0 0 2px var(--el-color-primary);
}
.swatch:focus-visible { outline: 2px solid var(--el-color-primary); outline-offset: 2px; }
.custom { display: flex; align-items: center; justify-content: space-between; font-size: 12px; color: var(--el-text-color-secondary); }

@media (max-width: 959px) {
  .side { display: none; }
  .hamburger { display: inline-flex; }
  .brand-mini { display: inline-flex; }
  .page { --page-pad: 16px; padding: var(--page-pad); }
  /* 平板宽度放不下完整搜索框，收成一个图标 */
  .search-btn .sb-text, .search-btn .sb-kbd { display: none; }
  .search-btn { width: 34px; padding: 0; justify-content: center; }
}
@media (max-width: 599px) {
  .topbar { padding: 0 14px; gap: 8px; height: 56px; }
  .crumb { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .relay-info, .uname, .brand-mini .bname, .update-chip { display: none; }
  /* 顶栏图标按钮按触摸目标放大，保持 56px 栏高内居中 */
  .hamburger, .icon-btn { min-width: 36px; min-height: 36px; }
  .user { padding: 4px 6px; }
  /* 底部导航高度统一成变量：页面留白、AI 输入框、回到底端按钮都按它算 */
  .main { --tabbar-h: 56px; }
  .page { --page-pad: 12px; padding: var(--page-pad);
          padding-bottom: calc(var(--page-pad) + var(--tabbar-h) + env(safe-area-inset-bottom)); }

  .tabbar {
    display: flex;
    position: fixed;
    left: 0;
    right: 0;
    bottom: 0;
    z-index: 20;
    height: 56px;
    padding-bottom: env(safe-area-inset-bottom);
    background: var(--el-bg-color);
    border-top: 1px solid var(--el-border-color-lighter);
  }
  .tab {
    flex: 1;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    gap: 2px;
    font-size: 11px;
    color: var(--el-text-color-secondary);
    text-decoration: none;
  }
  .tab.on { color: var(--el-color-primary); }
}
</style>

<style>
.nav-drawer .el-drawer__body {
  padding: 0;
  background: linear-gradient(180deg, #141b2b 0%, #0f1420 100%);
}
html.dark .nav-drawer .el-drawer__body {
  background: linear-gradient(180deg, #0b0f17 0%, #080b11 100%);
}
</style>

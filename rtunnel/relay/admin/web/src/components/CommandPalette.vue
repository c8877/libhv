<template>
  <el-dialog
    v-model="open"
    class="cmd-dlg"
    width="min(680px, 92vw)"
    top="10vh"
    :show-close="false"
    append-to-body
    @closed="reset"
  >
    <div class="cmd-box">
      <el-input
        ref="inputRef"
        v-model="q"
        class="cmd-input"
        size="large"
        placeholder="搜索页面、设备、页签或动作…"
        clearable
        @keydown.down.prevent="move(1)"
        @keydown.up.prevent="move(-1)"
        @keydown.enter.prevent="run()"
        @keydown.tab.prevent
      >
        <template #prefix><el-icon><Search /></el-icon></template>
      </el-input>

      <div ref="listRef" class="cmd-list" role="listbox" aria-label="命令与搜索结果">
        <template v-for="g in results" :key="g.label">
          <div class="cmd-group">{{ g.label }}</div>
          <el-button
            v-for="it in g.items"
            :key="it.id"
            text
            class="cmd-item"
            :class="{ on: it.idx === cur }"
            @click="run(it)"
            @mouseenter="cur = it.idx"
          >
            <el-icon class="cmd-ico"><component :is="it.icon || 'Document'" /></el-icon>
            <span class="cmd-main">
              <span class="cmd-title">{{ it.title }}</span>
              <span v-if="it.sub" class="cmd-sub">{{ it.sub }}</span>
            </span>
            <span v-if="it.badge" class="cmd-badge" :class="it.badge.tone">{{ it.badge.text }}</span>
            <el-icon v-if="it.idx === cur" class="cmd-enter"><Promotion /></el-icon>
          </el-button>
        </template>

        <div v-if="!flat.length" class="cmd-empty">
          <div class="cmd-empty-t">没有匹配的结果</div>
          <div class="muted">试试设备 ID、IP、页签名，或「部署」「告警」「i2c」。</div>
        </div>
      </div>

      <div class="cmd-foot">
        <span><kbd>↑</kbd><kbd>↓</kbd> 选择</span>
        <span><kbd>Enter</kbd> 打开</span>
        <span><kbd>Esc</kbd> 关闭</span>
        <span class="spacer" />
        <span v-if="devices.length">{{ devices.length }} 台设备可搜</span>
        <span v-else-if="devLoading">正在读取设备…</span>
      </div>
    </div>
  </el-dialog>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { navFor } from '@/shared/nav.js'
import { iconOf } from '@/shared/icons.js'
import { DEVICE_TABS, SYSOP_ENTRIES, PERIPHERAL_GROUPS, deviceNavQuery } from '@/shared/device-nav.js'

const route = useRoute()
const router = useRouter()

const open = ref(false)
const q = ref('')
const cur = ref(0)
const inputRef = ref(null)
const listRef = ref(null)

const devices = ref([])
// 插件条目从设备上的实际清单生成：装了新插件就能搜到，不用再往 SYSOP_ENTRIES 里加一行
const plugins = ref([])
let plugFetchedAt = 0
const devLoading = ref(false)
let devFetchedAt = 0

// 当前设备页：把该设备的页签、运维分组、外设分组都索引进来，
// 这样「5a8e i2c」可以一步到 I2C 扫描，不用先点四次。
const devid = computed(() => (route.path.startsWith('/agents/') ? String(route.params.devid || '') : ''))

const pageItems = computed(() => {
  const out = []
  for (const g of navFor(can)) {
    for (const n of g.items) {
      const meta = router.resolve(n.path).meta || {}
      out.push({
        id: 'page:' + n.path,
        title: meta.title || n.path,
        sub: g.label,
        icon: iconOf(n.icon),
        kw: (meta.title || '') + ' ' + g.label + ' ' + n.path,
        run: () => router.push(n.path),
      })
    }
  }
  return out
})

const actions = computed(() => {
  const out = []
  if (can('ai.chat')) {
    out.push({
      id: 'action:diagnose',
      title: 'AI 巡检平台',
      sub: '在线设备、离线、失败任务、快过期证书一次看完',
      icon: 'MagicStick',
      kw: 'ai 巡检 诊断 体检 检查 health check',
      run: () => router.push({ path: '/assistant', query: { q: DIAGNOSE_PROMPT } }),
    })
  }
  if (devid.value) {
    out.push({
      id: 'action:copy-devid',
      title: '复制当前设备 ID',
      sub: devid.value,
      icon: 'Postcard',
      kw: 'copy 复制 设备 id devid',
      run: () => copyText(devid.value),
    })
  }
  if (can('deploy.read')) {
    out.push({
      id: 'action:deploy',
      title: '部署 agent',
      sub: '安装包 / 一次性命令',
      icon: 'UploadFilled',
      kw: 'deploy 部署 安装 agent 上线',
      run: () => router.push('/deploy'),
    })
  }
  if (can('repo.read')) {
    out.push({
      id: 'action:files',
      title: '文件仓库',
      sub: '安装包与固件',
      icon: 'FolderOpened',
      kw: 'file repo 文件 仓库 安装包 固件',
      run: () => router.push('/files'),
    })
  }
  if (can('group.write')) {
    out.push({
      id: 'action:groups',
      title: '权限组',
      sub: '资源、设备范围与端口',
      icon: 'UserFilled',
      kw: 'group 权限 组 acl 授权',
      run: () => router.push('/groups'),
    })
  }
  if (can('alert.read')) {
    out.push({
      id: 'action:alerts',
      title: '未确认告警',
      icon: 'Bell',
      kw: 'alert 告警 离线 到期',
      run: () => router.push('/alerts'),
    })
  }
  return out
})

const deviceItems = computed(() => devices.value.map((d) => ({
  id: 'dev:' + d.devid,
  title: d.devid,
  sub: [d.hostname, d.ip || d.remote_addr, d.version].filter(Boolean).join(' · '),
  icon: 'Monitor',
  kw: [d.devid, d.hostname, d.name, d.note, d.ip, d.remote_addr, d.machine, d.board].filter(Boolean).join(' '),
  badge: { text: d.online ? '在线' : '离线', tone: d.online ? 'ok' : 'off' },
  run: () => router.push('/agents/' + encodeURIComponent(d.devid)),
})))

// 本地页没有账号体系，设备就在手边；管理台按插件权限过滤
const canSysopEntries = computed(() => route.path.startsWith('/local') || can('device.plugin.read'))

const localItems = computed(() => {
  if (!devid.value) return []
  const base = { path: '/agents/' + encodeURIComponent(devid.value) }
  const out = []
  for (const t of DEVICE_TABS) {
    out.push({
      id: 'tab:' + t.name,
      title: '页签 · ' + t.label,
      sub: '当前设备',
      icon: iconOf(t.icon),
      kw: t.label + ' ' + t.kw,
      run: () => router.push({ path: base.path, query: deviceNavQuery({}, { tab: t.name }) }),
    })
  }
  // 插件：按设备上实际加载的清单出条目；SYSOP_ENTRIES 只当同义词表用，
  // 让「防火墙」「诊断」这类习惯叫法也能命中对应插件。
  const alias = new Map(SYSOP_ENTRIES.map((g) => [g.plugin, g]))
  for (const p of plugins.value) {
    if (!canSysopEntries.value) continue
    const a = alias.get(p.id)
    out.push({
      id: 'plugin:' + p.id,
      title: '插件 · ' + (p.name || p.id),
      sub: p.description || p.id,
      icon: 'Box',
      kw: [p.id, p.name, p.description, a && a.kw].filter(Boolean).join(' '),
      run: () => router.push({ path: base.path, query: deviceNavQuery({}, { tab: 'plugins', plugin: p.id }) }),
    })
  }
  for (const p of PERIPHERAL_GROUPS) {
    if (!canSysopEntries.value) continue
    out.push({
      id: 'peri:' + p.name,
      title: '外设 · ' + p.label,
      icon: 'Cpu',
      kw: 'peripheral 外设 ' + p.label + ' ' + p.kw,
      run: () => router.push({
        path: base.path,
        query: deviceNavQuery({}, { tab: 'plugins', plugin: 'sysop-dev', group: p.name }),
      }),
    })
  }
  return out
})

function score(item, tokens) {
  if (!tokens.length) return 1
  const hay = (item.title + ' ' + (item.sub || '') + ' ' + (item.kw || '')).toLowerCase()
  let s = 0
  for (const t of tokens) {
    const idx = hay.indexOf(t)
    if (idx < 0) return 0
    s += idx === 0 ? 3 : 1
  }
  return s
}

const results = computed(() => {
  const tokens = q.value.trim().toLowerCase().split(/\s+/).filter(Boolean)
  const pick = (list) => list
    .map((it) => ({ it, s: score(it, tokens) }))
    .filter((x) => x.s > 0)
    .sort((a, b) => b.s - a.s)
    .map((x) => x.it)

  const groups = []
  if (devid.value) {
    const hit = pick(localItems.value)
    if (hit.length) groups.push({ label: '当前设备 · ' + devid.value, items: hit.slice(0, tokens.length ? 14 : 8) })
  }
  const devs = pick(deviceItems.value)
  if (devs.length) groups.push({ label: '设备', items: devs.slice(0, tokens.length ? 10 : 6) })
  const acts = pick(actions.value)
  if (acts.length) groups.push({ label: '动作', items: acts.slice(0, tokens.length ? 8 : 6) })
  const pages = pick(pageItems.value)
  if (pages.length) groups.push({ label: '页面', items: pages.slice(0, tokens.length ? 12 : 8) })

  let idx = 0
  const out = groups.map((g) => ({
    label: g.label,
    items: g.items.map((it) => ({ ...it, idx: idx++ })),
  }))
  return out
})

const flat = computed(() => results.value.flatMap((g) => g.items))

watch(q, () => { cur.value = 0 })
watch(flat, () => {
  if (cur.value >= flat.value.length) cur.value = Math.max(0, flat.value.length - 1)
})

function move(d) {
  if (!flat.value.length) return
  cur.value = (cur.value + d + flat.value.length) % flat.value.length
  nextTick(() => {
    const el = listRef.value && listRef.value.querySelector('.cmd-item.on')
    if (el && el.scrollIntoView) el.scrollIntoView({ block: 'nearest' })
  })
}

function run(item) {
  const it = item || flat.value[cur.value]
  if (!it) return
  open.value = false
  it.run()
}

function reset() {
  q.value = ''
  cur.value = 0
}

async function loadDevices(force) {
  if (!can('device.view')) return
  const now = Date.now()
  if (!force && devices.value.length && now - devFetchedAt < 30000) return
  devLoading.value = true
  try {
    const d = await Api.get('/api/v1/agents?limit=200')
    devices.value = (d.items || d || []).filter((x) => x && x.devid)
    devFetchedAt = Date.now()
  } catch (e) {
    devices.value = []
  } finally {
    devLoading.value = false
  }
}

async function loadPlugins() {
  if (!devid.value || !canSysopEntries.value) { plugins.value = []; return }
  if (plugins.value.length && Date.now() - plugFetchedAt < 30000) return
  try {
    const r = await Api.post('/api/v1/agents/' + encodeURIComponent(devid.value) + '/plugin', {
      data: { op: 'plugin_list' },
    })
    // 按需加载下「未 loaded」是正常空闲态，只有被停用的插件才不出现在命令面板里
    plugins.value = ((r && r.data && r.data.items) || []).filter((x) => x && x.id && x.enabled !== false)
    plugFetchedAt = Date.now()
  } catch (e) {
    plugins.value = []
  }
}

async function show() {
  open.value = true
  reset()
  await nextTick()
  if (inputRef.value) inputRef.value.focus()
  loadDevices(false)
  loadPlugins()
}

function onKey(e) {
  if ((e.metaKey || e.ctrlKey) && (e.key === 'k' || e.key === 'K')) {
    e.preventDefault()
    if (open.value) open.value = false
    else show()
  }
}

function onCommand() {
  show()
}

function copyText(text) {
  if (navigator.clipboard) navigator.clipboard.writeText(text).catch(() => {})
}

const DIAGNOSE_PROMPT = '请做一次平台巡检：1) 平台总览（在线设备/客户端/会话、告警状态）；' +
  '2) 指出离线设备、版本落后或负载/内存偏高的设备；' +
  '3) 汇总失败的分发/OTA 任务、最近的自愈触发与快过期证书；' +
  '4) 按优先级给出下一步排查建议。只依据工具数据，不要猜测。'

onMounted(() => {
  window.addEventListener('keydown', onKey)
  window.addEventListener('rt-command', onCommand)
})
onBeforeUnmount(() => {
  window.removeEventListener('keydown', onKey)
  window.removeEventListener('rt-command', onCommand)
})
</script>

<style scoped>
.cmd-box { display: flex; flex-direction: column; }
.cmd-input :deep(.el-input__wrapper) { box-shadow: none; padding-left: 4px; }
.cmd-input :deep(.el-input__inner) { font-size: 15px; }
.cmd-foot kbd {
  font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
  font-size: 11px;
  padding: 1px 5px;
  border-radius: 4px;
  border: 1px solid var(--el-border-color);
  background: var(--el-fill-color-light);
  color: var(--el-text-color-secondary);
}
.cmd-list {
  margin-top: 10px;
  max-height: min(56vh, 460px);
  overflow-y: auto;
  padding: 2px 0 6px;
}
.cmd-group {
  padding: 8px 10px 4px;
  font-size: 11.5px;
  font-weight: 600;
  letter-spacing: 0.02em;
  color: var(--el-text-color-secondary);
}
.cmd-item {
  display: flex;
  align-items: center;
  gap: 10px;
  width: 100%;
  height: auto;
  min-height: 42px;
  margin: 0;
  padding: 7px 10px;
  border-radius: 8px;
  justify-content: flex-start;
  text-align: left;
  color: var(--el-text-color-primary);
}
.cmd-item.on,
.cmd-item:hover {
  background: var(--el-fill-color-light);
}
.cmd-item.on { outline: 1px solid var(--el-color-primary-light-7); }
.cmd-ico { flex: none; color: var(--el-text-color-secondary); font-size: 16px; }
.cmd-item.on .cmd-ico { color: var(--el-color-primary); }
.cmd-main { display: flex; flex-direction: column; min-width: 0; flex: 1; line-height: 1.35; }
.cmd-title { font-size: 13.5px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.cmd-sub {
  font-size: 11.5px;
  color: var(--el-text-color-secondary);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.cmd-badge {
  flex: none;
  font-size: 11px;
  padding: 1px 7px;
  border-radius: 999px;
  border: 1px solid var(--el-border-color-lighter);
  color: var(--el-text-color-secondary);
}
.cmd-badge.ok { color: var(--el-color-success); border-color: var(--el-color-success-light-7); }
.cmd-badge.off { color: var(--el-text-color-secondary); }
.cmd-enter { flex: none; color: var(--el-color-primary); font-size: 14px; }
.cmd-empty { padding: 26px 12px 30px; text-align: center; }
.cmd-empty-t { font-size: 14px; font-weight: 600; margin-bottom: 6px; }
.cmd-foot {
  display: flex;
  align-items: center;
  gap: 14px;
  padding-top: 10px;
  border-top: 1px solid var(--el-border-color-lighter);
  font-size: 11.5px;
  color: var(--el-text-color-secondary);
}
.cmd-foot .spacer { flex: 1; }
</style>

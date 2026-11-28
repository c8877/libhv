<template>
  <div class="panel">
    <div class="panel-head">
      <h2>设备（C 侧）</h2>
      <span class="muted">共 {{ list.length }} 台 · {{ onlineCount }} 在线 · 5s 自动刷新</span>
      <el-radio-group v-model="statusFilter" size="small" class="filters">
        <el-radio-button value="all">全部 {{ list.length }}</el-radio-button>
        <el-radio-button value="online">在线 {{ onlineCount }}</el-radio-button>
        <el-radio-button value="offline">离线 {{ list.length - onlineCount }}</el-radio-button>
      </el-radio-group>
      <span class="spacer" />
      <el-input v-model="q" placeholder="搜索命名 / 设备 ID / IP" clearable class="search">
        <template #prefix><el-icon><Search /></el-icon></template>
      </el-input>
    </div>

    <div ref="tableWrap">
      <el-table :data="pageRows" v-loading="loading" row-class-name="row-click"
                @row-click="openRow" @row-contextmenu="openContextMenu"
                @sort-change="onSort">
        <el-table-column label="命名" min-width="180" prop="name" sortable="custom">
          <template #default="{ row }">
            <div class="nm-cell">
              <el-button v-if="canRename" link class="nm" :class="{ def: !row.name }"
                         :title="row.name ? '点击重命名' : '默认使用 MAC，点击命名'"
                         @click.stop="openRename(row)">
                <span class="nm-txt">{{ displayName(row) }}</span>
                <el-icon class="nm-ico"><EditPen /></el-icon>
              </el-button>
              <span v-else class="nm" :class="{ def: !row.name }">{{ displayName(row) }}</span>
              <el-tag v-if="!row.enabled" size="small" type="info" effect="plain">已停用</el-tag>
            </div>
          </template>
        </el-table-column>
        <el-table-column label="设备 ID" min-width="170" prop="devid" sortable="custom">
          <template #default="{ row }">
            <span class="mono" :title="row.devid">{{ row.devid }}</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="agent 版本" width="120" prop="version" sortable="custom">
          <template #default="{ row }">
            <span v-if="row.version" class="mono">v{{ row.version }}</span>
            <span v-else class="muted">—</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="IP" min-width="140" prop="ip" sortable="custom">
          <template #default="{ row }">
            <span v-if="row.ip" class="mono">{{ row.ip }}</span>
            <span v-else class="muted">—</span>
          </template>
        </el-table-column>
        <el-table-column label="在线状态" width="100" prop="online" sortable="custom">
          <template #default="{ row }">
            <el-tag :type="row.online ? 'success' : 'info'" size="small" effect="plain"
                    :title="row.online ? '' : (row.last_seen_ms ? '最后活跃 ' + ago(row.last_seen_ms) + ' 前' : '从未上线')">
              {{ row.online ? '在线' : '离线' }}
            </el-tag>
          </template>
        </el-table-column>
        <el-table-column :width="actionWidth" label="操作" align="center">
          <template #default="{ row }">
            <RowActions :items="actionsOf(row)" :dropdown-only="isPhone"
                        @action="(c) => onAction(c, row)" />
          </template>
        </el-table-column>
        <template #empty>
          <el-empty :description="q ? '没有匹配的设备' : '暂无设备'" :image-size="70">
            <el-button v-if="!q" @click="$router.push('/deploy')">从「部署」装一台</el-button>
          </el-empty>
        </template>
      </el-table>
    </div>

    <div class="foot">
      <el-pagination v-model:current-page="page" :page-size="per" :total="filtered.length"
                     layout="prev, pager, next, total" background />
    </div>

    <el-dialog v-model="nameDlg" title="设备命名" :width="isPhone ? '92%' : '440px'"
               append-to-body @closed="nameRow = null">
      <el-form ref="nameFormRef" :model="nameForm" :rules="nameRules" label-width="76px"
               @submit.prevent="saveName">
        <el-form-item label="设备 ID">
          <span class="mono">{{ nameRow ? nameRow.devid : '' }}</span>
        </el-form-item>
        <el-form-item label="命名" prop="name">
          <el-input v-model="nameForm.name" maxlength="64" show-word-limit clearable
                    placeholder="留空则显示 MAC" @keyup.enter="saveName" />
        </el-form-item>
        <div class="name-tip muted">
          命名只影响列表与详情页的显示，设备 ID 不变；留空恢复成 MAC。
        </div>
      </el-form>
      <template #footer>
        <el-button @click="nameDlg = false">取消</el-button>
        <el-button type="primary" :loading="nameBusy" @click="saveName">保存</el-button>
      </template>
    </el-dialog>

    <el-dialog v-model="webDlg" :title="'打开 Web · ' + (webRow ? displayName(webRow) : '')"
               :width="isPhone ? '92%' : '520px'" append-to-body @closed="webRow = null">
      <div v-loading="webLoading" class="web-pick">
        <div class="web-tip muted">选择 agent 已开放的转发端口</div>
        <el-radio-group v-if="webChips.length" v-model="webPort" class="web-chips">
          <el-radio v-for="c in webChips" :key="c.port" :value="String(c.port)"
                    class="web-chip" :title="'打开 ' + c.port + ' 端口'">
            <span class="web-label">{{ c.label }}</span>
            <span v-if="c.sub" class="web-sub">{{ c.sub }}</span>
          </el-radio>
        </el-radio-group>
        <div v-else-if="!webLoading" class="web-empty muted">
          该设备尚未上报开放端口，可直接输入端口号
        </div>
        <el-input v-model="webPort" size="small" class="web-input" placeholder="例如 80">
          <template #prepend>端口</template>
        </el-input>
        <div v-if="validPort" class="web-note muted">
          将在新标签页打开 <code>/device/{{ webRow && webRow.devid }}/{{ webPort }}/</code>
        </div>
      </div>
      <template #footer>
        <el-button @click="webDlg = false">取消</el-button>
        <el-button type="primary" :disabled="!validPort" @click="confirmWeb">打开</el-button>
      </template>
    </el-dialog>

    <teleport to="body">
      <!-- ui-allow-begin: 右键菜单跟随光标坐标，el-dropdown 只按触发元素定位 -->
      <div v-if="ctx.open" class="ctx-menu" :style="{ left: ctx.x + 'px', top: ctx.y + 'px' }"
           @contextmenu.prevent @mousedown.stop>
        <div class="ctx-head">{{ ctx.row ? displayName(ctx.row) : '' }}</div>
        <button class="ctx-item" @click="ctxAction('detail')">详情</button>
        <button v-if="canRename && ctx.row" class="ctx-item" @click="ctxAction('rename')">重命名</button>
        <button v-if="can('device.terminal') && ctx.row && ctx.row.caps_shell !== 0" class="ctx-item"
                @click="ctxAction('shell')">打开 Shell</button>
        <button v-if="can('device.port') && ctx.row && ctx.row.online" class="ctx-item"
                @click="ctxAction('web')">打开 Web</button>
        <div v-if="can('device.kick') && ctx.row && ctx.row.online" class="ctx-sep" />
        <button v-if="can('device.kick') && ctx.row && ctx.row.online" class="ctx-item danger"
                @click="ctxAction('kick')">强制下线</button>
      </div>
      <!-- ui-allow-end -->
    </teleport>
  </div>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { useRouter } from 'vue-router'
import RowActions from '@/components/RowActions.vue'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { ago } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'

const router = useRouter()
const { isPhone } = useBreakpoint()
const list = ref([])
const q = ref('')
const loading = ref(false)
const tableWrap = ref(null)
const tableW = ref(0)
const canRename = computed(() => can('device.rename'))
// 命名/ID/版本/IP/状态 的最小宽度合计；剩余空间给操作列，放不下时由 RowActions 收进 ...
const OTHER_COL_MIN = 720
const actionWidth = computed(() => {
  if (isPhone.value) return 56
  return Math.max(56, Math.min(210, tableW.value - OTHER_COL_MIN))
})

// 设备 ID 是 MAC（新装设备）或历史字符串；命名默认展示 MAC，读不出来就用 ID
function macOf(devid) {
  const m = String(devid || '').toLowerCase().match(/([0-9a-f]{12})$/)
  return m ? m[1].replace(/(.{2})(?=.)/g, '$1:') : ''
}

function displayName(row) {
  const n = (row && row.name ? String(row.name) : '').trim()
  if (n) return n
  return macOf(row && row.devid) || String((row && row.devid) || '')
}

const onlineCount = computed(() => list.value.filter((a) => a.online).length)

function actionsOf(row) {
  const out = []
  out.push({ key: 'detail', label: '详情' })
  if (canRename.value) out.push({ key: 'rename', label: '重命名' })
  if (can('device.terminal') && row.caps_shell !== 0 && row.online) out.push({ key: 'shell', label: 'Shell' })
  if (can('device.port') && row.online) out.push({ key: 'web', label: 'Web' })
  if (can('device.kick') && row.online) out.push({ key: 'kick', label: '下线', danger: true })
  return out
}

const statusFilter = ref('all')
const filtered = computed(() => {
  const k = q.value.trim().toLowerCase()
  const byStatus = list.value.filter((a) => statusFilter.value === 'all' ||
    (statusFilter.value === 'online' ? a.online : !a.online))
  if (!k) return byStatus
  return byStatus.filter((a) =>
    displayName(a).toLowerCase().includes(k) ||
    String(a.devid).toLowerCase().includes(k) ||
    macOf(a.devid).includes(k) ||
    String(a.ip || '').toLowerCase().includes(k))
})

// 排序在整份列表上做，避免只排当前页；默认在线优先，其次按命名
const sortState = ref({ prop: '', order: '' })
const sortVal = {
  name: (r) => displayName(r).toLowerCase(),
  devid: (r) => String(r.devid || '').toLowerCase(),
  version: (r) => versionNum(r.version),
  ip: (r) => ipNum(r.ip),
  online: (r) => (r.online ? 1 : 0),
}
function versionNum(v) {
  return String(v || '').split(/[^0-9]+/).filter(Boolean).slice(0, 4)
    .reduce((acc, n) => acc * 1000 + Number(n), 0)
}
function ipNum(ip) {
  const p = String(ip || '').split('.')
  if (p.length !== 4 || p.some((x) => x === '' || isNaN(Number(x)))) return 0
  return p.reduce((acc, n) => acc * 256 + Number(n), 0)
}
function onSort({ prop, order }) {
  sortState.value = { prop: prop || '', order: order || '' }
}
const sorted = computed(() => {
  const arr = filtered.value.slice()
  const { prop, order } = sortState.value
  const f = prop && order ? sortVal[prop] : null
  if (f) {
    arr.sort((a, b) => {
      const x = f(a), y = f(b)
      const r = typeof x === 'number' && typeof y === 'number'
        ? x - y
        : String(x).localeCompare(String(y))
      return order === 'descending' ? -r : r
    })
  } else {
    arr.sort((a, b) => (Number(b.online) - Number(a.online)) ||
      displayName(a).localeCompare(displayName(b)))
  }
  return arr
})

// 设备多起来后一屏放不下：分页只在本地切，5s 刷新不影响当前页
const page = ref(1)
const per = 20
const pageRows = computed(() => {
  const max = Math.max(1, Math.ceil(sorted.value.length / per))
  if (page.value > max) page.value = max
  return sorted.value.slice((page.value - 1) * per, page.value * per)
})
watch([q, statusFilter], () => { page.value = 1 })

async function refresh(silent) {
  if (!silent) loading.value = true
  try {
    list.value = await Api.get('/api/v1/agents')
  } catch (e) {
    if (!silent) ElMessage.error('加载失败：' + e.message)
  } finally {
    loading.value = false
  }
}

function onAction(cmd, row) {
  if (cmd === 'detail') openRow(row)
  else if (cmd === 'rename') openRename(row)
  else if (cmd === 'web') openWeb(row)
  else if (cmd === 'shell') openShell(row)
  else if (cmd === 'kick') kick(row)
}

const ctx = ref({ open: false, x: 0, y: 0, row: null })

function openContextMenu(row, column, event) {
  event.preventDefault()
  const w = 176
  const h = 280
  ctx.value = {
    open: true,
    row,
    x: Math.max(8, Math.min(event.clientX, window.innerWidth - w - 8)),
    y: Math.max(8, Math.min(event.clientY, window.innerHeight - h - 8)),
  }
}

function closeContextMenu() {
  ctx.value = { ...ctx.value, open: false }
}

function ctxAction(cmd) {
  const row = ctx.value.row
  closeContextMenu()
  if (row) onAction(cmd, row)
}

function openRow(row) {
  router.push('/agents/' + encodeURIComponent(row.devid))
}

function openShell(row) {
  router.push('/terminal/' + encodeURIComponent(row.devid))
}

// ---------------------------------------------------------------- 命名
const nameDlg = ref(false)
const nameRow = ref(null)
const nameBusy = ref(false)
const nameFormRef = ref(null)
const nameForm = reactive({ name: '' })
const nameRules = {
  name: [{ max: 64, message: '最多 64 个字符', trigger: 'blur' }],
}

function openRename(row) {
  if (!canRename.value) return
  nameRow.value = row
  nameForm.name = row.name || ''
  nameDlg.value = true
  nextTick(() => {
    if (nameFormRef.value) nameFormRef.value.clearValidate()
  })
}

async function saveName() {
  const ok = await nameFormRef.value.validate().catch(() => false)
  if (!ok || !nameRow.value) return
  nameBusy.value = true
  try {
    const devid = nameRow.value.devid
    const r = await Api.put('/api/v1/agents/' + encodeURIComponent(devid) + '/name',
      { name: nameForm.name })
    // 就地更新，5s 轮询会再拉一次全量
    const row = list.value.find((x) => x.devid === devid)
    if (row) row.name = (r && r.name) || ''
    nameDlg.value = false
    ElMessage.success('已保存命名')
  } catch (e) {
    ElMessage.error('保存失败：' + e.message)
  } finally {
    nameBusy.value = false
  }
}

// ---------------------------------------------------------------- 打开 Web
const webDlg = ref(false)
const webRow = ref(null)
const webPort = ref('')
const webChips = ref([])
const webLoading = ref(false)
const validPort = computed(() => {
  const p = Number(webPort.value)
  return Number.isInteger(p) && p >= 1 && p <= 65535
})

// 字典里的端口 -> 名称，用于 chip 显示；无 dict.read 时静默跳过
async function portNames() {
  const names = new Map()
  if (!can('dict.read')) return names
  try {
    const d = await Api.get('/api/v1/permission/dicts?kind=ports&page=1&page_size=200')
    for (const it of d.items || []) {
      const v = String(it.value || '')
      const m = v.match(/^(\d+)(?:-(\d+))?$/)
      if (!m || !it.name) continue
      names.set([Number(m[1]), Number(m[2] || m[1])], it.name)
    }
  } catch (e) { /* 无权限或接口异常时只显示端口号 */ }
  return names
}

function nameOfPort(names, port) {
  for (const [range, name] of names) {
    if (port >= range[0] && port <= range[1]) return name
  }
  return ''
}

async function openWeb(row) {
  webRow.value = row
  webDlg.value = true
  webLoading.value = true
  webChips.value = []
  webPort.value = ''
  try {
    let ports = Array.isArray(row.caps_ports) ? row.caps_ports.slice() : null
    if (!ports) {
      // 老列表数据或刚上线：向设备要一次全量 sysinfo 拿 caps.ports
      try {
        const r = await Api.get('/api/v1/agents/' + encodeURIComponent(row.devid) + '/sysinfo?mode=full')
        const c = (r.sysinfo && r.sysinfo.caps) || {}
        ports = Array.isArray(c.ports) ? c.ports : []
      } catch (e) {
        ports = []
      }
    }
    const list = Array.from(new Set(ports.map(Number).filter((p) => p >= 1 && p <= 65535)))
    list.sort((a, b) => a - b)
    const names = await portNames()
    webChips.value = list.map((p) => {
      const name = nameOfPort(names, p)
      return { port: p, label: name || String(p), sub: name ? String(p) : '' }
    })
    const first = list.includes(80) ? 80 : list[0]
    if (!webPort.value) webPort.value = first ? String(first) : ''
  } finally {
    webLoading.value = false
  }
}

function confirmWeb() {
  if (!validPort.value || !webRow.value) return
  const url = '/device/' + encodeURIComponent(webRow.value.devid) + '/' +
    encodeURIComponent(webPort.value) + '/'
  webDlg.value = false
  window.open(url, '_blank')
}

async function kick(row) {
  try {
    await ElMessageBox.confirm(displayName(row) + ' 将下线并由 agent 退避重连。', '强制下线', {
      type: 'warning',
      confirmButtonText: '下线',
      cancelButtonText: '取消',
    })
  } catch (e) { return }
  try {
    await Api.post('/api/v1/agents/' + encodeURIComponent(row.devid) + '/kick')
    ElMessage.success('已下线 ' + displayName(row))
    refresh(true)
  } catch (e) {
    ElMessage.error('操作失败：' + e.message)
  }
}

let timer = null
let ro = null
function onKeydown(e) {
  if (e.key === 'Escape') closeContextMenu()
}

onMounted(() => {
  refresh()
  timer = setInterval(() => refresh(true), 5000)
  window.addEventListener('click', closeContextMenu)
  window.addEventListener('scroll', closeContextMenu, true)
  window.addEventListener('resize', closeContextMenu)
  window.addEventListener('keydown', onKeydown)
  if (tableWrap.value) {
    tableW.value = tableWrap.value.clientWidth
    if (typeof ResizeObserver !== 'undefined') {
      ro = new ResizeObserver((es) => { tableW.value = es[0].contentRect.width })
      ro.observe(tableWrap.value)
    }
  }
})
onBeforeUnmount(() => {
  if (timer) clearInterval(timer)
  if (ro) ro.disconnect()
  window.removeEventListener('click', closeContextMenu)
  window.removeEventListener('scroll', closeContextMenu, true)
  window.removeEventListener('resize', closeContextMenu)
  window.removeEventListener('keydown', onKeydown)
})
</script>

<style scoped>
.foot { display: flex; justify-content: flex-end; margin-top: 12px; }
.search { width: 260px; }
.filters { flex: 0 0 auto; }
.mono { font-family: ui-monospace, Menlo, Consolas, monospace; font-size: 12.5px; }
:deep(.row-click) { cursor: pointer; }
.nm-cell { display: flex; align-items: center; gap: 6px; min-width: 0; }
.nm {
  display: inline-flex; align-items: center; gap: 4px; min-width: 0; max-width: 100%;
  padding: 0; border: 0; background: none; font: inherit; color: var(--el-text-color-primary);
  text-align: left;
}
.nm.def, .nm.def.el-button { color: var(--el-text-color-regular); font-family: ui-monospace, Menlo, Consolas, monospace; font-size: 12.5px; }
.nm.el-button { height: auto; padding: 0; border-radius: 4px; }
.nm.el-button:hover { color: var(--el-color-primary); }
.nm-txt { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.nm-ico { font-size: 12px; opacity: 0; transition: opacity .12s; }
.nm.el-button:hover .nm-ico, .nm.el-button:focus-visible .nm-ico { opacity: 1; }
.name-tip { margin: -4px 0 0 76px; font-size: 12px; line-height: 1.6; }
.ctx-menu {
  position: fixed;
  z-index: 3000;
  min-width: 176px;
  padding: 6px;
  border-radius: 8px;
  background: var(--el-bg-color-overlay, #fff);
  border: 1px solid var(--el-border-color-light, #e4e7ed);
  box-shadow: 0 6px 24px rgba(0, 0, 0, 0.18);
}
.ctx-head {
  padding: 4px 10px 6px;
  margin-bottom: 4px;
  font-size: 12px;
  color: var(--el-text-color-secondary, #909399);
  border-bottom: 1px solid var(--el-border-color-lighter, #ebeef5);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.ctx-item {
  display: block;
  width: 100%;
  padding: 7px 10px;
  border: 0;
  border-radius: 6px;
  background: none;
  text-align: left;
  font-size: 13px;
  color: var(--el-text-color-regular, #606266);
  cursor: pointer;
}
.ctx-item:hover { background: var(--el-fill-color-light, #f5f7fa); }
.ctx-item.danger { color: var(--el-color-danger, #f56c6c); }
.ctx-sep { height: 1px; margin: 4px 6px; background: var(--el-border-color-lighter, #ebeef5); }
.web-pick { min-height: 96px; }
.web-tip { font-size: 12px; margin-bottom: 8px; }
.web-chips { display: flex; flex-wrap: wrap; gap: 6px; margin-bottom: 12px; }
.web-chip {
  display: inline-flex; align-items: center; height: 26px; margin-right: 0; padding: 0 10px;
  border: 1px solid var(--el-border-color); border-radius: 13px;
  background: var(--el-fill-color-light);
}
.web-chip :deep(.el-radio__input) { display: none; }
.web-chip :deep(.el-radio__label) {
  display: inline-flex; align-items: center; gap: 4px; padding: 0;
  font-size: 12px; line-height: 1; color: var(--el-text-color-regular);
}
.web-chip:hover { border-color: var(--el-color-primary-light-5); }
.web-chip.is-checked {
  background: var(--el-color-primary-light-9); border-color: var(--el-color-primary-light-5);
}
.web-chip.is-checked :deep(.el-radio__label) { color: var(--el-color-primary); }
.web-label { max-width: 150px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.web-sub { font-size: 11px; opacity: .75; font-family: ui-monospace, Menlo, Consolas, monospace; }
.web-empty { font-size: 12px; margin-bottom: 8px; }
.web-input { margin-bottom: 8px; }
.web-note { font-size: 12px; line-height: 1.5; }
.web-note code { font-family: ui-monospace, Menlo, Consolas, monospace; }
@media (max-width: 599px) {
  .search { width: 100%; }
  .panel-head { flex-wrap: wrap; }
  .filters { order: 3; width: 100%; }
  .web-label { max-width: 110px; }
}
</style>

<template>
  <div class="panel">
    <div class="panel-head">
      <h2>设备（C 侧）</h2>
      <span class="muted">共 {{ allCount }} 台 · {{ onlineCount }} 在线 · {{ listError ? '自动刷新' : '5s 自动刷新' }}</span>
      <el-radio-group v-model="statusFilter" size="small" class="filters">
        <el-radio-button value="all">全部 {{ allCount }}</el-radio-button>
        <el-radio-button value="online">在线 {{ onlineCount }}</el-radio-button>
        <el-radio-button value="offline">离线 {{ offlineCount }}</el-radio-button>
      </el-radio-group>
      <span class="spacer" />
      <el-input v-model="q" placeholder="搜索命名 / 设备 ID / IP" clearable class="search">
        <template #prefix><el-icon><Search /></el-icon></template>
      </el-input>
    </div>

    <el-alert v-if="listError" class="load-err" type="error" :closable="false" show-icon>
      <template #title>
        <span class="err-line">
          列表加载失败：{{ listError }}
          <el-button link type="primary" size="small" @click="reload">重试</el-button>
        </span>
      </template>
    </el-alert>

    <!-- 键盘：上下选行、回车开详情、Shift+F10/菜单键打开右键菜单 -->
    <div ref="tableWrap" class="table-wrap" tabindex="0" role="region"
         aria-label="设备列表：上下方向键选择设备，回车打开详情，Shift+F10 打开操作菜单"
         @keydown="onTableKey">
      <el-table ref="tableRef" :data="pageRows" v-loading="loading" row-key="devid"
                highlight-current-row
                row-class-name="row-click" @selection-change="onSelect"
                @row-click="openRow" @row-contextmenu="openContextMenu"
                @sort-change="onSort">
        <!-- 跨页保留选中：批量下线/分发时经常要选好几页的设备 -->
        <el-table-column type="selection" width="42" reserve-selection />
        <el-table-column label="命名" :min-width="isPhone ? 210 : 180" prop="name" sortable="custom">
          <template #default="{ row }">
            <!-- 手机：名称 + 状态 + ID 挤在两行里，点名称进详情，改名走右侧铅笔 -->
            <template v-if="isPhone">
              <div class="nm-cell">
                <span class="nm nm-static" :class="{ def: !row.name }">
                  <span class="nm-txt">{{ displayName(row) }}</span>
                </span>
                <el-tag :type="row.online ? 'success' : 'info'" size="small" effect="plain"
                        :title="statusTitle(row)">{{ row.online ? '在线' : '离线' }}</el-tag>
                <el-tag v-if="!row.enabled" size="small" type="info" effect="plain">已停用</el-tag>
                <el-button v-if="canRename" link class="nm-edit" aria-label="重命名"
                           @click.stop="openRename(row)">
                  <el-icon><EditPen /></el-icon>
                </el-button>
              </div>
              <div class="nm-sub mono">{{ row.devid }}</div>
            </template>
            <div v-else class="nm-cell">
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
        <el-table-column v-if="!isPhone" label="设备 ID" min-width="170" prop="devid" sortable="custom">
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
        <el-table-column v-if="!isPhone" label="资源" width="184">
          <template #default="{ row }">
            <div v-if="row.online && hasMetrics(row)" class="res-cell">
              <div class="res-line"><span class="res-k">CPU</span><span class="res-v mono">{{ cpuText(row) }}</span></div>
              <div class="res-line"><span class="res-k">内存</span><span class="res-v mono">{{ memText(row) }}</span></div>
            </div>
            <span v-else class="muted">—</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="在线状态" width="100" prop="online" sortable="custom">
          <template #default="{ row }">
            <el-tag :type="row.online ? 'success' : 'info'" size="small" effect="plain"
                    :title="statusTitle(row)">
              {{ row.online ? '在线' : '离线' }}
            </el-tag>
          </template>
        </el-table-column>
        <el-table-column :width="actionWidth" label="操作" align="center">
          <template #default="{ row }">
            <RowActions v-if="actionsOf(row).length" :items="actionsOf(row)" :dropdown-only="isPhone"
                        @action="(c) => onAction(c, row)" />
            <span v-else class="muted">—</span>
          </template>
        </el-table-column>
        <template #empty>
          <el-empty :description="q ? '没有匹配的设备' : '暂无设备'" :image-size="70">
            <el-button v-if="!q" @click="$router.push('/deploy')">从「部署」装一台</el-button>
          </el-empty>
        </template>
      </el-table>
    </div>

    <!-- 有选中项才出现的批量操作条：动作跟着选择走，不常驻占位 -->
    <div v-if="sel.length" class="selbar">
      <span class="selcount">已选 {{ sel.length }} 台</span>
      <span class="spacer" />
      <el-button size="small" @click="exportSel">导出 CSV</el-button>
      <el-button v-if="can('dist.write')" size="small" @click="toDistribute">分发</el-button>
      <el-button v-if="can('dist.write')" size="small" @click="toOta">升级</el-button>
      <el-button v-if="canKick" size="small" type="danger" plain :loading="kickBusy"
                 @click="kickSel">下线</el-button>
      <el-button size="small" text @click="clearSel">取消选择</el-button>
    </div>

    <div class="foot">
      <el-pagination v-model:current-page="page" v-model:page-size="per" :page-sizes="[20, 50, 100]"
                     :total="total" :layout="pagerLayout" background
                     @current-change="onPageChange" @size-change="onSizeChange" />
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
                    placeholder="留空则显示 MAC" @keyup.enter="saveName">
            <template v-if="aiReady && nameRow" #suffix>
              <AiAssist mode="field" form-key="agents.rename" :values="aiValues"
                        :context="aiContext" focus="name" @apply="applyAi" />
            </template>
          </el-input>
        </el-form-item>
        <div class="name-tip muted">
          命名只影响列表与详情页的显示，设备 ID 不变；留空恢复成 MAC。
        </div>
      </el-form>
      <template #footer>
        <el-button @click="nameDlg = false">取消</el-button>
        <AiAssist v-if="aiReady && nameRow" mode="form" form-key="agents.rename"
                  :values="aiValues" :context="aiContext" @apply="applyAi" />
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
      <div v-if="ctx.open" ref="ctxMenu" class="ctx-menu" role="group" aria-label="设备操作"
           :style="{ left: ctx.x + 'px', top: ctx.y + 'px' }"
           @contextmenu.prevent @mousedown.stop @keydown="onCtxKey">
        <div class="ctx-head">{{ ctx.row ? displayName(ctx.row) : '' }}</div>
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
import { useRoute, useRouter } from 'vue-router'
import RowActions from '@/components/RowActions.vue'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { ago, downloadBlob, kbText } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { usePolling } from '@/shared/usePolling.js'
import AiAssist from '@/components/AiAssist.vue'
import { applyAssist, noteAssistSubmit } from '@/shared/ai-assist.js'

const router = useRouter()
const route = useRoute()
const { isPhone } = useBreakpoint()
const list = ref([])
// 搜索/状态直接从 URL 初始化，避免赋值再触发 watch 造成首屏多打一次请求
const q = ref(typeof route.query.q === 'string' ? route.query.q : '')
const loading = ref(true)
const tableWrap = ref(null)
const tableW = ref(0)
const canRename = computed(() => can('device.rename'))
// 命名/ID/版本/IP/资源/状态 的最小宽度合计；剩余空间给操作列，放不下时由 RowActions 收进 ...
const OTHER_COL_MIN = 900
const actionWidth = computed(() => {
  if (isPhone.value) return 56
  return Math.max(56, Math.min(210, tableW.value - OTHER_COL_MIN))
})

// 设备 ID 是 MAC（新装设备）或历史字符串；命名默认展示 MAC，读不出来就用 ID
function macOf(devid) {
  const m = String(devid || '').toLowerCase().match(/([0-9a-f]{12})$/)
  return m ? m[1].replace(/(.{2})(?=.)/g, '$1:') : ''
}

function statusTitle(row) {
  return row.online ? '' : (row.last_seen_ms ? '最后活跃 ' + ago(row.last_seen_ms) + ' 前' : '从未上线')
}

// 资源列：relay 缓存的最近一次 SYSINFO 采样（cpu_usage 采样不到时是 null）
function hasMetrics(row) {
  const cpu = Number(row.cpu_usage)
  return (Number.isFinite(cpu) && cpu >= 0) || Number(row.mem_total_kb) > 0
}
function cpuText(row) {
  const raw = Number(row.cpu_usage)
  if (!Number.isFinite(raw) || raw < 0) return '—'
  return Math.round(Math.max(0, Math.min(100, raw))) + '%'
}
function memText(row) {
  const total = Number(row.mem_total_kb) || 0
  if (!total) return '—'
  const avail = Number(row.mem_available_kb) || 0
  const used = Math.max(0, total - avail)
  return kbText(used) + ' / ' + kbText(total)
}

function displayName(row) {
  const n = (row && row.name ? String(row.name) : '').trim()
  if (n) return n
  return macOf(row && row.devid) || String((row && row.devid) || '')
}

// 汇总来自服务端（整份在线/离线集合），当前页只是其中一段
const total = ref(0)
const onlineCount = ref(0)
const offlineCount = ref(0)
const allCount = computed(() => onlineCount.value + offlineCount.value)

// 详情走行点击、重命名走命名列点击，操作列只留在列表里做不到的动作
function actionsOf(row) {
  const out = []
  if (can('device.terminal') && row.caps_shell !== 0 && row.online) out.push({ key: 'shell', label: 'Shell' })
  if (can('device.port') && row.online) out.push({ key: 'web', label: 'Web' })
  if (can('device.kick') && row.online) out.push({ key: 'kick', label: '下线', danger: true })
  return out
}

const statusFilter = ref(['all', 'online', 'offline'].includes(route.query.status)
  ? route.query.status
  : 'all')

// 排序交给服务端：只排当前页是错的
const sortState = ref({ prop: '', order: '' })
function onSort({ prop, order }) {
  sortState.value = { prop: prop || '', order: order || '' }
  page.value = 1
  clearSelOnFilter()
  syncQuery()
  reload()
}

const page = ref(1)
const per = ref(20)
const pageRows = computed(() => list.value)
const pagerLayout = computed(() => (isPhone.value
  ? 'prev, pager, next'
  : 'total, sizes, prev, pager, next, jumper'))

// ---------------------------------------------------------------- 选中与批量
const tableRef = ref(null)
const sel = ref([])          // 选中的 devid，跨页保留
const selRows = ref([])      // 对应的行数据（导出用）
const kickBusy = ref(false)
const canKick = computed(() => can('device.kick'))

function onSelect(rows) {
  selRows.value = rows
  sel.value = rows.map((r) => r.devid)
}

function clearSel() {
  if (tableRef.value) tableRef.value.clearSelection()
  sel.value = []
  selRows.value = []
}

// 换筛选/排序后旧选择多半已经不在视野里，清掉免得误操作
function clearSelOnFilter() {
  if (sel.value.length) clearSel()
}

let filterTimer = 0
watch([q, statusFilter], () => {
  page.value = 1
  clearSelOnFilter()
  clearTimeout(filterTimer)
  filterTimer = setTimeout(() => {
    syncQuery()
    reload()
  }, 250)
})

async function load() {
  let url = '/api/v1/agents?page=' + page.value + '&per_page=' + per +
    '&status=' + encodeURIComponent(statusFilter.value)
  const kw = q.value.trim()
  if (kw) url += '&q=' + encodeURIComponent(kw)
  const { prop, order } = sortState.value
  if (prop && order) url += '&sort=' + prop + '&dir=' + (order === 'ascending' ? 1 : -1)
  try {
    const r = await Api.get(url)
    list.value = r.items || []
    total.value = r.total || 0
    onlineCount.value = r.online || 0
    offlineCount.value = r.offline || 0
  } finally {
    loading.value = false
  }
}

// 轮询：页面不可见暂停、失败退避；错误就地显示，不再静默吞掉
const { error: listError, refresh: reload } = usePolling(load, { interval: 5000 })

function onPageChange() {
  loading.value = true
  syncQuery()
  reload()
}

function onSizeChange() {
  page.value = 1
  syncQuery()
  loading.value = true
  reload()
}

// ---------------------------------------------------------------- URL 状态
// 页码/筛选/排序写进 query：刷新、发给同事、收藏都能回到同一屏。
// 用 replace 是为了不在每次输入时塞一条历史；代价是后退直接离开本页。
function syncQuery() {
  const nq = {}
  if (page.value > 1) nq.page = String(page.value)
  if (per.value !== 20) nq.per = String(per.value)
  if (statusFilter.value !== 'all') nq.status = statusFilter.value
  const kw = q.value.trim()
  if (kw) nq.q = kw
  const { prop, order } = sortState.value
  if (prop && order) {
    nq.sort = prop
    nq.dir = order === 'ascending' ? '1' : '-1'
  }
  router.replace({ query: nq }).catch(() => {})
}

function readQuery() {
  const qq = route.query
  const p = parseInt(qq.page, 10)
  if (p > 0) page.value = p
  const pp = parseInt(qq.per, 10)
  if (pp === 20 || pp === 50 || pp === 100) per.value = pp
  if (typeof qq.sort === 'string' && qq.sort) {
    sortState.value = { prop: qq.sort, order: qq.dir === '-1' ? 'descending' : 'ascending' }
  }
}

// ---------------------------------------------------------------- 批量动作
function csvCell(v) {
  const t = String(v == null ? '' : v)
  return /[",\n]/.test(t) ? '"' + t.replace(/"/g, '""') + '"' : t
}

function exportSel() {
  if (!selRows.value.length) return
  const lines = ['devid,name,ip,version,online,last_seen_ms']
  for (const r of selRows.value) {
    lines.push([
      csvCell(r.devid), csvCell(displayName(r)), csvCell(r.ip), csvCell(r.version),
      r.online ? 'online' : 'offline', csvCell(r.last_seen_ms || ''),
    ].join(','))
  }
  downloadBlob(new Blob(['\ufeff' + lines.join('\r\n')], { type: 'text/csv;charset=utf-8' }),
    'devices-' + new Date().toISOString().slice(0, 10) + '.csv')
}

function toDistribute() {
  router.push({ path: '/distribute', query: { devids: sel.value.join(',') } })
}

function toOta() {
  router.push({ path: '/ota', query: { devids: sel.value.join(',') } })
}

async function kickSel() {
  const n = sel.value.length
  if (!n) return
  try {
    await ElMessageBox.confirm(
      '将把选中的 ' + n + ' 台设备踢下线，agent 会自动退避重连。', '批量下线', {
        type: 'warning',
        confirmButtonText: '下线 ' + n + ' 台',
        cancelButtonText: '取消',
      })
  } catch (e) { return }
  kickBusy.value = true
  try {
    const r = await Api.post('/api/v1/agents/batch-kick', { devids: sel.value })
    if (r.ok) ElMessage.success('已下线 ' + r.ok + ' 台')
    const failed = (r.items || []).filter((x) => !x.ok)
    if (failed.length) {
      const lines = failed.slice(0, 30).map((x) => x.devid + '：' + (x.error || '失败'))
      ElMessageBox.alert(
        lines.join('\n') + (failed.length > 30 ? '\n…还有 ' + (failed.length - 30) + ' 台' : ''),
        '有 ' + failed.length + ' 台未下线', { type: 'warning' })
    }
    clearSel()
    reload()
  } catch (e) {
    ElMessage.error('批量下线失败：' + e.message)
  } finally {
    kickBusy.value = false
  }
}

function onAction(cmd, row) {
  if (cmd === 'web') openWeb(row)
  else if (cmd === 'shell') openShell(row)
  else if (cmd === 'kick') kick(row)
}

const ctx = ref({ open: false, x: 0, y: 0, row: null })
const ctxMenu = ref(null)
const curIdx = ref(-1)

// 弹出后把焦点交给第一项，键盘用户能直接选
function focusCtx() {
  nextTick(() => {
    const el = ctxMenu.value && ctxMenu.value.querySelector('.ctx-item')
    if (el) el.focus()
  })
}

function placeCtx(row, x, y) {
  const w = 176
  const h = 280
  ctx.value = {
    open: true,
    row,
    x: Math.max(8, Math.min(x, window.innerWidth - w - 8)),
    y: Math.max(8, Math.min(y, window.innerHeight - h - 8)),
  }
  focusCtx()
}

function openContextMenu(row, column, event) {
  event.preventDefault()
  // 离线设备没有可用动作时不弹菜单，避免右键只出一个标题
  if (!actionsOf(row).length) return
  placeCtx(row, event.clientX, event.clientY)
}

function closeContextMenu() {
  ctx.value = { ...ctx.value, open: false }
}

// 表格键盘：方向键在行间移动当前行，回车进详情，菜单键/Shift+F10 弹菜单
function onTableKey(e) {
  const rows = pageRows.value
  if (!rows.length) return
  // 行内按钮/输入框自己的键盘行为优先，别被表格的 Enter/方向键截走
  const t = e.target
  if (t && t !== tableWrap.value && t.closest && t.closest('button, a, input, textarea')) return
  if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    e.preventDefault()
    const step = e.key === 'ArrowDown' ? 1 : -1
    curIdx.value = Math.max(0, Math.min(rows.length - 1, curIdx.value + step))
    if (tableRef.value) tableRef.value.setCurrentRow(rows[curIdx.value])
    return
  }
  if (e.key === 'Enter') {
    const row = rows[curIdx.value]
    if (row) {
      e.preventDefault()
      openRow(row)
    }
    return
  }
  if (e.key === 'Escape') {
    closeContextMenu()
    return
  }
  if (e.key === 'ContextMenu' || (e.key === 'F10' && e.shiftKey)) {
    const row = rows[curIdx.value]
    if (!row) return
    e.preventDefault()
    if (!actionsOf(row).length) return
    const tr = tableWrap.value && tableWrap.value.querySelector('tr.current-row')
    const r = tr ? tr.getBoundingClientRect() : { left: 40, bottom: 120 }
    placeCtx(row, r.left + 28, r.bottom - 12)
  }
}

// 菜单内：上下移动、Esc 关闭并把焦点还给表格
function onCtxKey(e) {
  const items = ctxMenu.value ? Array.from(ctxMenu.value.querySelectorAll('.ctx-item')) : []
  if (!items.length) return
  const i = items.indexOf(document.activeElement)
  if (e.key === 'ArrowDown') {
    e.preventDefault()
    items[(i + 1 + items.length) % items.length].focus()
  } else if (e.key === 'ArrowUp') {
    e.preventDefault()
    items[(i - 1 + items.length) % items.length].focus()
  } else if (e.key === 'Escape') {
    e.preventDefault()
    closeContextMenu()
    if (tableWrap.value) tableWrap.value.focus()
  } else if (e.key === 'Tab') {
    closeContextMenu()
  }
}

// 鼠标点行时同步当前行，之后按方向键不会从第一行重新开始
function rememberRow(row) {
  curIdx.value = pageRows.value.indexOf(row)
}

function ctxAction(cmd) {
  const row = ctx.value.row
  closeContextMenu()
  if (row) onAction(cmd, row)
}

function openRow(row) {
  rememberRow(row)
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

const aiReady = computed(() => can('ai.chat') && canRename.value)
const aiValues = computed(() => ({ name: nameForm.name }))
const aiContext = computed(() => ({
  devid: nameRow.value ? nameRow.value.devid : '',
  hostname: nameRow.value ? (nameRow.value.hostname || '') : '',
  os: nameRow.value ? (nameRow.value.os || '') : '',
  model: nameRow.value ? (nameRow.value.model || '') : '',
}))
function applyAi(r) {
  const { applied } = applyAssist(nameForm, r)
  if (applied) ElMessage.success('已填入建议名，确认后点「保存」')
}

async function saveName() {
  const ok = await nameFormRef.value.validate().catch(() => false)
  if (!ok || !nameRow.value) return
  noteAssistSubmit('agents.rename', nameForm)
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
const webToken = ref('')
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
    webToken.value = ''
    let ports = Array.isArray(row.caps_ports) ? row.caps_ports.slice() : null
    // 本地页写操作需要设备令牌，打开前取一次全量 sysinfo 拿 caps.ports 与 caps.web_token
    try {
      const r = await Api.get('/api/v1/agents/' + encodeURIComponent(row.devid) + '/sysinfo?mode=full')
      const c = (r.sysinfo && r.sysinfo.caps) || {}
      if (Array.isArray(c.ports)) ports = c.ports.slice()
      if (c.web_token) webToken.value = String(c.web_token)
    } catch (e) {
      if (!ports) ports = []
    }
    if (!ports) ports = []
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
  let url = '/device/' + encodeURIComponent(webRow.value.devid) + '/' +
    encodeURIComponent(webPort.value) + '/'
  if (webToken.value) url += '?token=' + encodeURIComponent(webToken.value)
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
    reload()
  } catch (e) {
    ElMessage.error('操作失败：' + e.message)
  }
}

let ro = null
function onKeydown(e) {
  if (e.key === 'Escape') closeContextMenu()
}

readQuery()

onMounted(() => {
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
.res-cell { display: flex; flex-direction: column; gap: 1px; line-height: 1.45; }
.res-line { display: flex; align-items: baseline; gap: 6px; white-space: nowrap; }
.res-k { width: 28px; color: var(--el-text-color-secondary); font-size: 11.5px; }
.res-v { color: var(--el-text-color-primary); font-size: 12px; }
:deep(.row-click) { cursor: pointer; }
.selbar {
  position: sticky;
  bottom: 0;
  z-index: 5;
  display: flex;
  align-items: center;
  gap: 8px;
  margin-top: 10px;
  padding: 8px 12px;
  border: 1px solid var(--el-border-color-light);
  border-radius: 10px;
  background: var(--el-bg-color-overlay, var(--el-bg-color));
  box-shadow: 0 6px 20px rgba(0, 0, 0, 0.12);
  flex-wrap: wrap;
}
.selbar .selcount { font-size: 13px; font-weight: 600; }
.table-wrap { border-radius: 10px; outline: none; }
.table-wrap:focus-visible { outline: 2px solid var(--el-color-primary); outline-offset: 2px; }
.load-err { margin-bottom: 10px; }
.err-line { display: inline-flex; align-items: center; gap: 8px; }
.nm-cell { display: flex; align-items: center; gap: 6px; min-width: 0; }
.nm-static { cursor: inherit; }
.nm-sub { margin-top: 2px; font-size: 11.5px; color: var(--el-text-color-secondary); overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.nm-edit { padding: 0 2px; height: auto; color: var(--el-text-color-secondary); }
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
  /* 底栏操作条吸在 tabbar 上方，长列表滚动时不会被盖住 */
  .selbar { bottom: calc(var(--tabbar-h, 0px) + env(safe-area-inset-bottom)); }
}
</style>

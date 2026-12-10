<template>
  <div class="proc-tab">
    <div class="tab-bar">
      <span class="muted">{{ summaryText }}</span>
      <span class="spacer" />
      <el-input v-model="query" size="small" clearable class="proc-search"
                placeholder="PID / 名称 / 命令行 / 用户" />
      <el-select v-if="isPhone" v-model="sort" size="small" class="proc-sort" @change="onSort">
        <el-option label="按 CPU" value="cpu" />
        <el-option label="按内存" value="mem" />
        <el-option label="按 PID" value="pid" />
        <el-option label="按启动" value="start" />
        <el-option label="按用户" value="user" />
        <el-option label="按名称" value="comm" />
        <el-option label="按线程" value="threads" />
      </el-select>
      <el-checkbox v-model="showKernel" size="small">内核线程</el-checkbox>
      <el-select v-model="period" size="small" class="proc-auto" @change="onPeriod">
        <el-option label="不自动刷新" :value="0" />
        <el-option v-for="p in [1, 2, 3, 5, 10, 20, 30]" :key="p" :label="p + 's 自动刷新'" :value="p" />
      </el-select>
      <el-button size="small" @click="load(true)">刷新</el-button>
    </div>

    <el-alert v-if="err" :title="err" type="warning" :closable="false" show-icon class="net-alert" />
    <div v-else-if="ts" class="net-cached proc-ts">采集于 {{ time(ts) }}
      <span v-if="cached" class="muted">· 缓存</span>
      <span v-if="truncated" class="muted">· 结果已截断，可搜索缩小范围</span>
    </div>

    <!-- 键盘：上下选行、回车看详情、Shift+F10 弹菜单，和左侧设备列表一致 -->
    <div v-if="!isPhone" ref="wrapEl" class="table-wrap" tabindex="0" role="region"
         aria-label="进程列表：上下方向键选择，回车查看详情，Shift+F10 打开操作菜单"
         @keydown="onTableKey">
      <el-table ref="tableEl" :data="entries" v-loading="loading" size="small"
                highlight-current-row row-class-name="row-click"
                :default-sort="{ prop: sort, order: dir > 0 ? 'ascending' : 'descending' }"
                @sort-change="onSortChange"
                @row-click="rememberRow"
                @row-contextmenu="openMenu" @row-dblclick="showDetail">
        <el-table-column label="PID" width="82" prop="pid" sortable="custom" :sort-orders="TEXT_ORDERS">
          <template #default="{ row }"><span class="mono">{{ row.pid }}</span></template>
        </el-table-column>
        <el-table-column label="用户" min-width="96" prop="user" show-overflow-tooltip
                         sortable="custom" :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">{{ row.user || '—' }}</template>
        </el-table-column>
        <el-table-column label="状态" width="86">
          <template #default="{ row }">
            <el-tag size="small" :type="stateTone(row)">{{ row.state_text }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column label="CPU" width="82" align="right" prop="cpu"
                         sortable="custom" :sort-orders="NUM_ORDERS">
          <template #default="{ row }"><span class="num">{{ (Number(row.cpu_pct) || 0).toFixed(1) }}%</span></template>
        </el-table-column>
        <el-table-column label="内存" width="88" align="right" prop="mem"
                         sortable="custom" :sort-orders="NUM_ORDERS">
          <template #default="{ row }"><span class="num">{{ kbText(row.rss_kb) }}</span></template>
        </el-table-column>
        <el-table-column label="线程" width="70" align="right" prop="threads"
                         sortable="custom" :sort-orders="NUM_ORDERS">
          <template #default="{ row }"><span class="num">{{ row.threads }}</span></template>
        </el-table-column>
        <el-table-column label="命令" min-width="260" prop="comm" show-overflow-tooltip
                         sortable="custom" :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <span class="mono pcmd">{{ row.cmd }}</span>
            <el-tag v-if="row.kernel" size="small" type="info" effect="plain" class="inline-tag">内核</el-tag>
          </template>
        </el-table-column>
        <el-table-column label="启动时间" width="150" prop="start"
                         sortable="custom" :sort-orders="NUM_ORDERS">
          <template #default="{ row }"><span class="muted">{{ time(row.start_ms) }}</span></template>
        </el-table-column>
        <el-table-column label="操作" :width="can('device.proc.signal') ? 116 : 72" align="right">
          <template #default="{ row }">
            <el-button link type="primary" size="small" @click.stop="showDetail(row)">详情</el-button>
            <el-dropdown v-if="can('device.proc.signal')" trigger="click" class="proc-row-more"
                         @command="(c) => rowCmd(c, row)">
              <el-button link size="small" aria-label="更多进程操作">
                <el-icon><MoreFilled /></el-icon>
              </el-button>
              <template #dropdown>
                <el-dropdown-menu>
                  <el-dropdown-item command="signal">发送信号</el-dropdown-item>
                  <el-dropdown-item command="term" divided>结束（SIGTERM）</el-dropdown-item>
                </el-dropdown-menu>
              </template>
            </el-dropdown>
          </template>
        </el-table-column>
        <template #empty><div class="muted">没有匹配的进程</div></template>
      </el-table>
    </div>

    <div v-else class="net-cards" v-loading="loading">
      <div v-for="r in entries" :key="r.pid" class="net-card">
        <div class="nc-top">
          <span class="mono strong">{{ r.pid }}</span>
          <span class="muted">{{ r.comm }}</span>
          <span class="spacer" />
          <el-tag size="small" :type="stateTone(r)">{{ r.state_text }}</el-tag>
          <el-button size="small" link type="primary" @click.stop="openMenuAt($event, r)">操作</el-button>
        </div>
        <div class="nc-line muted mono">{{ r.cmd }}</div>
        <div class="nc-line">CPU {{ (Number(r.cpu_pct) || 0).toFixed(1) }}% · 内存 {{ kbText(r.rss_kb) }} · {{ r.threads }} 线程</div>
        <div class="nc-line muted">{{ r.user }} · {{ time(r.start_ms) }}</div>
      </div>
      <div v-if="!entries.length" class="muted pad">没有匹配的进程</div>
    </div>

    <div v-if="total > 5" class="net-pager">
      <el-pagination small background layout="total, sizes, prev, pager, next"
                     :total="total" :page-sizes="PAGE_SIZES"
                     :page-size="per" v-model:current-page="page"
                     @size-change="onSize" @current-change="onPage" />
    </div>

    <!-- 右键 / Shift+F10 菜单：键盘选中行后也能走到同样的动作 -->
    <!-- ui-allow-begin: 右键菜单跟随光标坐标，el-dropdown 只按触发元素定位 -->
    <div v-if="ctx.open" class="pctx-menu" :style="{ left: ctx.x + 'px', top: ctx.y + 'px' }"
         role="menu" @click.stop>
      <div class="pctx-title mono">PID {{ ctx.row && ctx.row.pid }}</div>
      <button class="pctx-item" role="menuitem" @click="ctxAction('detail')">详情</button>
      <template v-if="can('device.proc.signal')">
        <button class="pctx-item" role="menuitem" @click="ctxAction('signal')">信号</button>
        <button class="pctx-item danger" role="menuitem" @click="ctxAction('kill')">结束进程</button>
      </template>
    </div>
    <!-- ui-allow-end -->

    <el-dialog v-model="detailOpen" title="进程详情" width="560px">
      <div v-if="detail" class="proc-detail">
        <el-alert v-if="detail.error" type="warning" :closable="false" show-icon
                  :title="'读取进程失败：' + detail.error" />
        <div class="pd-row"><span class="k">PID</span><span class="v mono">{{ detail.pid }}</span></div>
        <div class="pd-row"><span class="k">父进程</span><span class="v mono">{{ detail.ppid }}</span></div>
        <div class="pd-row"><span class="k">用户</span><span class="v">{{ detail.user || '—' }} <span class="muted">uid {{ detail.uid }}</span></span></div>
        <div class="pd-row"><span class="k">状态</span><span class="v">{{ detail.state_text }} <span class="muted">{{ detail.state }}</span></span></div>
        <div class="pd-row"><span class="k">内存</span><span class="v">RSS {{ kbText(detail.rss_kb) }} · 虚拟 {{ kbText(detail.vsz_kb) }} · 峰值 {{ kbText(detail.vmpeak_kb) }}<template v-if="detail.vmswap_kb"> · Swap {{ kbText(detail.vmswap_kb) }}</template></span></div>
        <div class="pd-row"><span class="k">线程</span><span class="v">{{ detail.threads }}</span></div>
        <div class="pd-row"><span class="k">CPU 时间</span><span class="v">{{ (Number(detail.cpu_sec) || 0).toFixed(2) }} 秒</span></div>
        <div class="pd-row"><span class="k">启动时间</span><span class="v">{{ time(detail.start_ms) }}</span></div>
        <div class="pd-row"><span class="k">可执行文件</span><span class="v mono break">{{ detail.exe || '—' }}</span></div>
        <div class="pd-row"><span class="k">工作目录</span><span class="v mono break">{{ detail.cwd || '—' }}</span></div>
        <div class="pd-row"><span class="k">命令行</span><span class="v mono break">{{ detail.cmd || '—' }}</span></div>
      </div>
      <template #footer>
        <el-button @click="detailOpen = false">关闭</el-button>
        <el-button v-if="can('device.proc.signal')" type="primary" @click="signalFromDetail">发送信号</el-button>
      </template>
    </el-dialog>

    <el-dialog v-model="signalOpen" title="发送信号" width="460px">
      <div class="signal-body">
        <div class="signal-row">
          <span class="k">目标</span>
          <div class="vcontrol mono">{{ signal.pid }} {{ signal.comm }}</div>
        </div>
        <div class="signal-row">
          <span class="k">信号</span>
          <el-select v-model="signal.signal" size="small">
            <el-option v-for="s in PROC_SIGNALS" :key="s.value" :label="s.label" :value="s.value" />
          </el-select>
        </div>
      </div>
      <div class="muted proc-signal-note">信号会立即作用于目标进程；SIGKILL 与 SIGSTOP 无法被进程捕获。</div>
      <template #footer>
        <el-button @click="signalOpen = false">取消</el-button>
        <el-button type="primary" :loading="sending" @click="sendSignal">发送</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, reactive, ref, watch } from 'vue'
import { MoreFilled } from '@element-plus/icons-vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { NUM_ORDERS, TEXT_ORDERS } from '@/shared/tableSort.js'
import { kbText, time } from '@/shared/utils.js'

const props = defineProps({
  devid: { type: String, required: true },
  isPhone: { type: Boolean, default: false },
  // 页签当前是否可见：隐藏时停掉自动刷新，别在后台空转
  active: { type: Boolean, default: false },
})
const emit = defineEmits(['summary'])

const agentBase = computed(() => '/api/v1/agents/' + encodeURIComponent(props.devid))
const PAGE_SIZES = [5, 10, 20, 50]
const PROC_SIGNALS = [
  { value: 15, label: 'SIGTERM (15) 优雅结束' },
  { value: 9, label: 'SIGKILL (9) 强制结束' },
  { value: 2, label: 'SIGINT (2) 中断' },
  { value: 1, label: 'SIGHUP (1) 挂断' },
  { value: 10, label: 'SIGUSR1 (10)' },
  { value: 12, label: 'SIGUSR2 (12)' },
  { value: 18, label: 'SIGCONT (18) 继续' },
  { value: 19, label: 'SIGSTOP (19) 暂停' },
]
const PROC_SORT_TYPES = {
  pid: 'text', user: 'text',
  cpu: 'num', mem: 'num', threads: 'num', comm: 'text', start: 'num',
}

const sort = ref('cpu')
const dir = ref(-1)
const query = ref('')
const showKernel = ref(false)
const data = ref(null)
const loading = ref(false)
const err = ref('')
const ts = ref(0)
const cached = ref(false)
const page = ref(1)
const per = ref(10)
const period = ref(0)
const timer = ref(null)
const wrapEl = ref(null)
const tableEl = ref(null)
let curIdx = 0
let queryTimer = null
let busy = false

const detailOpen = ref(false)
const detail = ref(null)
const signalOpen = ref(false)
const sending = ref(false)
const signal = reactive({ pid: 0, comm: '', signal: 15 })
const ctx = reactive({ open: false, x: 0, y: 0, row: null })

const entries = computed(() => (data.value && data.value.entries) || [])
const total = computed(() => {
  const n = data.value
  if (!n) return 0
  return n.matched == null ? entries.value.length : (Number(n.matched) || 0)
})
const truncated = computed(() => !!(data.value && data.value.truncated))
const summaryText = computed(() => {
  const s = data.value && data.value.summary
  if (!s) return ''
  const f = (v) => (Number(v) || 0).toFixed(2)
  const base = `${s.total} 进程 · ${s.threads} 线程 · 负载 ${f(s.load1)} / ${f(s.load5)} / ${f(s.load15)} · 内存 ${kbText(s.mem_used_kb)} / ${kbText(s.mem_total_kb)}`
  const all = Number(s.total) || 0
  const shown = Number(total.value) || 0
  const hiddenKernel = !showKernel.value ? all - shown : 0
  if (query.value.trim()) return base + ` · 匹配 ${shown}`
  // 关掉「内核线程」后进程数会明显变少，必须说明少在哪，否则像数据缺失
  if (hiddenKernel > 0) return base + ` · 显示 ${shown}（已隐藏 ${hiddenKernel} 个内核线程）`
  return base
})

function stateTone(row) {
  if (!row) return 'info'
  if (row.state === 'R') return 'success'
  if (row.state === 'Z') return 'danger'
  if (row.state === 'D' || row.state === 'T' || row.state === 't') return 'warning'
  return 'info'
}

async function load(refresh, silent) {
  if (!can('device.proc.read')) return
  if (busy && silent) return
  busy = true
  if (!silent) loading.value = true
  try {
    const q = encodeURIComponent(query.value.trim())
    const r = await Api.get(agentBase.value + '/procs?sort=' + sort.value +
      '&dir=' + dir.value + '&q=' + q +
      '&kernel=' + (showKernel.value ? '1' : '0') +
      '&page=' + page.value + '&page_size=' + per.value +
      (refresh ? '&refresh=1' : ''))
    data.value = r
    ts.value = Number((r && r.ts) || 0) || Date.now()
    cached.value = !!(r && r.cached)
    err.value = ''
    const pages = Number(r && r.pages) || 1
    if (page.value > pages) page.value = pages
    // 概览的「N 进程 · M 线程」和负载用同一份 summary，避免父组件再拉一遍列表
    if (r && r.summary) emit('summary', r.summary)
  } catch (e) {
    if (e.status === 404) err.value = '设备离线，无法读取进程'
    else if (e.status === 504) err.value = '采集超时，请稍后重试'
    else err.value = '进程加载失败：' + e.message
  } finally {
    busy = false
    loading.value = false
  }
}

function onPage() { load(false, false) }

function onSortChange({ prop, order }) {
  if (!order) return
  const d = order === 'descending' ? -1 : 1
  if (prop === sort.value && d === dir.value) return
  sort.value = prop
  dir.value = d
  page.value = 1
  load(false)
}

function onSort() {
  page.value = 1
  dir.value = PROC_SORT_TYPES[sort.value] === 'num' ? -1 : 1
  load(false)
}

function onSize(size) {
  per.value = Number(size) || 10
  page.value = 1
  load(false, false)
}

function stopTimer() {
  if (timer.value) {
    clearInterval(timer.value)
    timer.value = null
  }
}

function startTimer() {
  stopTimer()
  const sec = Number(period.value) || 0
  if (sec <= 0 || !props.active || !can('device.proc.read')) return
  timer.value = setInterval(() => {
    if (props.active && !document.hidden) load(true, true)
  }, sec * 1000)
}

function onPeriod() { startTimer() }

function rememberRow(row) {
  curIdx = entries.value.indexOf(row)
}

// 与左侧设备列表同一套键盘：↑↓ 移行、Enter 看详情、Shift+F10/菜单键弹操作菜单。
// 行内按钮自己的 Enter 行为优先，先让出去，否则会连开两个弹窗。
function onTableKey(e) {
  const rows = entries.value
  if (!rows.length) return
  const t = e.target
  if (t && t !== wrapEl.value && t.closest && t.closest('button, a, input, textarea')) return
  if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    e.preventDefault()
    const step = e.key === 'ArrowDown' ? 1 : -1
    curIdx = Math.max(0, Math.min(rows.length - 1, curIdx + step))
    if (tableEl.value) tableEl.value.setCurrentRow(rows[curIdx])
    return
  }
  if (e.key === 'Enter') {
    const row = rows[curIdx]
    if (!row) return
    e.preventDefault()
    showDetail(row)
    return
  }
  if (e.key === 'Escape') {
    ctx.open = false
    return
  }
  if (e.key === 'ContextMenu' || (e.key === 'F10' && e.shiftKey)) {
    const row = rows[curIdx]
    if (!row) return
    e.preventDefault()
    const tr = wrapEl.value && wrapEl.value.querySelector('tr.current-row')
    const r = tr ? tr.getBoundingClientRect() : { left: 40, bottom: 140 }
    openMenuAt({ preventDefault() {}, clientX: r.left + 28, clientY: r.bottom - 12 }, row)
  }
}

function openMenu(row, column, event) {
  const e = event
  if (!e || typeof e.clientX !== 'number') return
  e.preventDefault()
  placeMenu(row, e.clientX, e.clientY)
}

function openMenuAt(event, row) {
  event.preventDefault()
  placeMenu(row, event.clientX, event.clientY)
}

function placeMenu(row, x, y) {
  ctx.row = row
  ctx.x = Math.min(x, window.innerWidth - 190)
  ctx.y = Math.min(y, window.innerHeight - 150)
  ctx.open = true
}

// 点空白处/滚动就收起，和原来的右键菜单行为一致
function onDocPointer(e) {
  if (e.target && e.target.closest && e.target.closest('.pctx-menu')) return
  ctx.open = false
}
function onDocScroll() { ctx.open = false }
watch(() => ctx.open, (on) => {
  const m = on ? 'addEventListener' : 'removeEventListener'
  document[m]('pointerdown', onDocPointer, true)
  window[m]('scroll', onDocScroll, true)
})

function rowCmd(op, row) {
  if (op === 'signal') openSignal(row)
  else if (op === 'term') kill(row)
}

function ctxAction(op) {
  const row = ctx.row
  ctx.open = false
  if (!row) return
  if (op === 'detail') showDetail(row)
  else if (op === 'signal') openSignal(row)
  else if (op === 'kill') kill(row)
}

async function showDetail(row) {
  detailOpen.value = true
  detail.value = null
  try {
    const d = await Api.get(agentBase.value + '/procs/' + row.pid)
    // 进程可能在列表与详情之间退出：用列表里的基础信息兜底，并显示失败原因，
    // 不要弹一个只有标题的空窗
    detail.value = d && d.error
      ? { pid: row.pid, comm: row.comm, user: row.user, state: row.state,
          state_text: row.state_text, threads: row.threads, error: d.error }
      : d
  } catch (e) {
    ElMessage.error('详情加载失败：' + e.message)
    detailOpen.value = false
  }
}

function openSignal(row) {
  signal.pid = row.pid
  signal.comm = row.comm || ''
  signal.signal = 15
  signalOpen.value = true
}

function signalFromDetail() {
  if (!detail.value) return
  detailOpen.value = false
  openSignal(detail.value)
}

async function sendSignalTo(pid, sig, comm) {
  try {
    const r = await Api.post(agentBase.value + '/procs/signal', { pid, signal: sig })
    if (r && r.ok) ElMessage.success(`已向 ${pid}${comm ? '（' + comm + '）' : ''} 发送信号 ${sig}`)
    else ElMessage.error('发送失败：' + ((r && r.error) || '未知错误'))
    load(true, true)
  } catch (e) {
    ElMessage.error('发送失败：' + e.message)
  }
}

async function sendSignal() {
  sending.value = true
  try {
    await sendSignalTo(signal.pid, signal.signal, signal.comm)
    signalOpen.value = false
  } finally {
    sending.value = false
  }
}

async function kill(row) {
  try {
    await ElMessageBox.confirm(
      `结束进程 ${row.pid}（${row.comm}）？将发送 SIGTERM，进程可能自行忽略。`,
      '结束进程', { type: 'warning', confirmButtonText: '结束', cancelButtonText: '取消' })
  } catch (e) { return }
  await sendSignalTo(row.pid, 15, row.comm)
}

watch(query, () => {
  page.value = 1
  if (queryTimer) clearTimeout(queryTimer)
  queryTimer = setTimeout(() => load(false, false), 300)
})
watch(showKernel, () => {
  page.value = 1
  load(false, false)
})
watch(() => props.active, (on) => {
  if (!on) {
    stopTimer()
    ctx.open = false
    return
  }
  load(false)
  startTimer()
})

// 组件随 lazy 页签首次进入才挂载：挂载即加载，不用父组件再驱动一次
if (can('device.proc.read')) load(false)
startTimer()

onBeforeUnmount(() => {
  stopTimer()
  if (queryTimer) clearTimeout(queryTimer)
  document.removeEventListener('pointerdown', onDocPointer, true)
  window.removeEventListener('scroll', onDocScroll, true)
})

defineExpose({ load })
</script>

<style scoped>
.num { font-variant-numeric: tabular-nums; }
.proc-search { width: 240px; }
.proc-sort { width: 108px; }
.proc-auto { width: 136px; }
.proc-ts { display: flex; gap: 6px; }
.pcmd { font-size: 12px; }
.proc-row-more { margin-left: 6px; }
.inline-tag { margin-left: 6px; }

/* 进程表用和左侧设备列表相同的键盘导航，需要有可见的焦点与当前行 */
.table-wrap { border-radius: 8px; }
.table-wrap:focus-visible { outline: 2px solid var(--el-color-primary-light-5); outline-offset: 2px; }
.table-wrap :deep(.row-click) { cursor: pointer; }

.pctx-menu {
  position: fixed;
  z-index: 3000;
  min-width: 168px;
  padding: 4px;
  background: var(--el-bg-color-overlay, #fff);
  border: 1px solid var(--el-border-color-light, #e4e7ed);
  border-radius: 8px;
  box-shadow: 0 6px 24px rgba(0, 0, 0, 0.12);
}
.pctx-title {
  padding: 4px 8px 6px;
  font-size: 12px;
  color: var(--el-text-color-secondary);
  border-bottom: 1px solid var(--el-border-color-lighter, #ebeef5);
  margin-bottom: 4px;
}
.pctx-item {
  display: block;
  width: 100%;
  padding: 7px 10px;
  border: 0;
  border-radius: 6px;
  background: transparent;
  color: var(--el-text-color-regular);
  font-size: 13px;
  text-align: left;
  cursor: pointer;
}
.pctx-item:hover { background: var(--el-fill-color-light, #f5f7fa); }
.pctx-item.danger { color: var(--el-color-danger); }
.pctx-item.danger:hover { background: rgba(229, 83, 75, 0.08); }

.proc-detail { display: flex; flex-direction: column; gap: 4px; }
.pd-row { display: flex; gap: 12px; padding: 4px 0; font-size: 13px; line-height: 20px; }
.pd-row .k { flex: 0 0 84px; color: var(--el-text-color-secondary); }
.pd-row .v { flex: 1 1 auto; min-width: 0; }
.pd-row .v.break { word-break: break-all; }

.signal-body { display: flex; flex-direction: column; gap: 10px; }
.signal-row { display: flex; align-items: center; gap: 12px; }
.signal-row .k { flex: 0 0 42px; font-size: 13px; color: var(--el-text-color-secondary); }
.signal-row .vcontrol {
  flex: 1 1 auto;
  min-width: 0;
  padding: 6px 10px;
  border-radius: 6px;
  background: var(--el-fill-color-light);
}
.signal-row :deep(.el-select) { width: 100%; }
.proc-signal-note { margin-top: 10px; font-size: 12px; }
</style>

<template>
<div class="panel feat-panel obs-panel">
    <el-segmented v-model="monitorView" class="monitor-switch" size="small"
                  :options="MONITOR_VIEWS" @change="setMonitorView" />
    <el-tabs v-model="tab" class="feat-tabs hide-nav" @tab-change="onObsTab">
      <el-tab-pane label="采样曲线" name="series">
        <div class="tab-bar">
          <el-switch v-model="sampleAuto" active-text="自动采集" @change="onSampleAuto" />
          <span class="spacer" />
          <el-button size="small" @click="selectAllSeries">全选</el-button>
          <el-button size="small" @click="clearSeries">清空</el-button>
          <el-button size="small" @click="pullSeries(true)">全量</el-button>
        </div>
        <div class="series-bar">
          <span class="series-label">指标</span>
          <el-select ref="seriesSelectRef" v-model="selected" multiple filterable
                     placeholder="选择指标" class="series-select" @change="onSeriesPick">
            <template #header>
              <div class="series-pop-head">已选 {{ selected.length }} / {{ enabledCfg.length }}</div>
            </template>
            <el-option v-for="c in enabledCfg" :key="c.series" :label="seriesLabel(c.series)" :value="c.series" />
            <template #footer>
              <div class="series-pop-actions">
                <el-button v-if="canMetricEdit" size="small" text @click.stop="openProcPick">添加进程…</el-button>
                <el-button size="small" text @click.stop="selectAllSeries">全选</el-button>
                <el-button size="small" text @click.stop="clearSeries">清空</el-button>
              </div>
            </template>
          </el-select>
        </div>
        <div v-if="enabledCfg.length && canMetricEdit" class="series-tip">
          取消进程指标会停止该进程采样并释放缓存；系统指标只隐藏曲线。恢复采样到「采样配置」打开开关
        </div>
        <div v-else-if="enabledCfg.length" class="series-tip">
          本地页只读：取消 chip 只隐藏曲线，采样配置请在管理台修改
        </div>
        <div v-if="!enabledCfg.length" class="muted">该设备还没有启用的采样指标，可在「采样配置」中添加</div>
        <template v-else>
          <div v-show="hasUnit('percent')" class="chart-box">
            <div class="chart-title">百分比</div>
            <canvas ref="percentEl" />
          </div>
          <div v-show="hasUnit('proc-cpu')" class="chart-box">
            <div class="chart-title">进程 CPU (%)</div>
            <div v-if="!unitHasPoints('proc-cpu')" class="chart-empty">等待第一个采样点…</div>
            <canvas ref="procCpuEl" />
          </div>
          <div v-show="hasUnit('proc-mem')" class="chart-box">
            <div class="chart-title">进程内存 (%)</div>
            <div v-if="!unitHasPoints('proc-mem')" class="chart-empty">等待第一个采样点…</div>
            <canvas ref="procMemEl" />
          </div>
          <div v-show="hasUnit('load')" class="chart-box">
            <div class="chart-title">负载</div>
            <canvas ref="loadEl" />
          </div>
          <div v-show="hasUnit('rate')" class="chart-box">
            <div class="chart-title">速率</div>
            <canvas ref="rateEl" />
          </div>
          <div v-show="hasUnit('temp')" class="chart-box">
            <div class="chart-title">温度 (°C)</div>
            <canvas ref="tempEl" />
          </div>
        </template>
      </el-tab-pane>
      <el-tab-pane label="采样配置" name="metric" lazy>
        <div class="tab-bar">
          <span class="muted">{{ seriesCfg.length }} 项 · {{ unsyncedCount }} 项未同步</span>
          <span v-if="!canMetricEdit" class="muted">· 本地页只读，采样配置请在管理台修改</span>
          <span class="spacer" />
          <el-button v-if="canMetricEdit" size="small" @click="openAddMetric">+ 添加指标</el-button>
        </div>
        <el-table ref="metricTable" class="row-edit-table" :data="metricPageRows" size="small" row-key="series" :show-header="!isPhone" @row-click="onMetricRow">
          <el-table-column type="expand">
            <template #default="{ row }">
              <div class="metric-edit" @click.stop>
                <div class="vform metric-form">
                  <div class="vform-row">
                    <span class="vlabel">采样间隔</span>
                    <div class="vcontrol">
                      <el-input-number v-model="row.interval_sec" :min="1" :max="300" :disabled="!canMetricEdit" size="small" />
                      <span class="vunit">秒</span>
                    </div>
                  </div>
                  <div class="vform-row">
                    <span class="vlabel">保留点数</span>
                    <div class="vcontrol">
                      <el-input-number v-model="row.points" :min="60" :max="86400" :disabled="!canMetricEdit" size="small" />
                      <span class="vunit">点</span>
                    </div>
                  </div>
                  <div class="vform-row">
                    <span class="vlabel">预计保留</span>
                    <div class="vcontrol"><span class="vreadonly num">{{ dur(row) }}</span></div>
                  </div>
                  <div class="vform-row">
                    <span class="vlabel">同步状态</span>
                    <div class="vcontrol"><span class="muted">{{ metricHint(row) }}</span></div>
                  </div>
                  <div class="vform-actions">
                    <span class="spacer" />
                    <el-button v-if="canMetricEdit" size="small" type="danger" plain @click="deleteMetric(row)">删除</el-button>
                    <el-button size="small" @click="cancelMetric">取消</el-button>
                    <el-button v-if="canMetricEdit" size="small" type="primary" @click="saveMetricRow(row)">保存并下发</el-button>
                  </div>
                </div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="isPhone" min-width="0">
            <template #default="{ row }">
              <div class="metric-card">
                <div class="metric-card-top">
                  <b>{{ seriesLabel(row.series) }}</b><span class="sub">{{ unitLabel(row.series) }}</span>
                  <span class="grow" />
                  <el-switch :model-value="row.enabled" :disabled="!canMetricEdit" @click.stop @change="(v) => toggleMetric(row, v)" />
                </div>
                <div class="metric-card-meta metric-card-sub">
                  <span class="num">{{ row.interval_sec }} s · {{ row.points }} 点 · {{ dur(row) }}</span>
                  <span class="grow" />
                  <span class="sync" :class="row.enabled ? (row.synced ? 'ok' : 'warn') : 'off'">
                    {{ row.enabled ? (row.synced ? '已同步' : '未同步') : '禁用' }}
                  </span>
                </div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="指标" min-width="150">
            <template #default="{ row }">
              <b>{{ seriesLabel(row.series) }}</b><span class="sub">{{ unitLabel(row.series) }}</span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="间隔" width="90">
            <template #default="{ row }"><span class="num">{{ row.interval_sec }} s</span></template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="保留" min-width="130">
            <template #default="{ row }">
              <span class="num">{{ row.points }} 点</span><span class="sub">· {{ dur(row) }}</span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="同步" width="110">
            <template #default="{ row }">
              <span class="sync" :class="row.enabled ? (row.synced ? 'ok' : 'warn') : 'off'">
                {{ row.enabled ? (row.synced ? '已同步' : '未同步') : '禁用' }}
              </span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="启用" width="80">
            <template #default="{ row }">
              <el-switch :model-value="row.enabled" :disabled="!canMetricEdit" @click.stop @change="(v) => toggleMetric(row, v)" />
            </template>
          </el-table-column>
          <template #empty><div class="muted">暂无配置</div></template>
        </el-table>
        <div v-if="seriesCfg.length > 5" class="net-pager">
          <el-pagination small background layout="total, sizes, prev, pager, next"
                         :total="seriesCfg.length" :page-sizes="PAGE_SIZES"
                         :page-size="metricPer" v-model:current-page="metricPage"
                         @size-change="onMetricSize" />
        </div>
      </el-tab-pane>
    </el-tabs>
  </div>

  <el-dialog v-model="addMetricOpen" title="添加采样指标" width="420px">
    <el-checkbox-group v-model="addMetricPick" class="cand-list">
      <el-checkbox v-for="c in addCandidates" :key="c" :value="c">{{ c }}</el-checkbox>
    </el-checkbox-group>
    <div v-if="!addCandidates.length" class="muted">没有可添加的指标</div>
    <template #footer>
      <el-button @click="addMetricOpen = false">取消</el-button>
      <el-button type="primary" :disabled="!addMetricPick.length" @click="addMetrics">添加</el-button>
    </template>
  </el-dialog>

  <el-dialog v-model="procPickOpen" title="添加进程指标" width="640px">
    <div class="tab-bar">
      <el-input v-model="procPickQuery" size="small" placeholder="搜索进程名或 PID" clearable
                class="proc-pick-query" @keyup.enter="loadProcPick" @clear="loadProcPick" />
      <el-button size="small" @click="loadProcPick">搜索</el-button>
      <span class="spacer" />
      <span class="muted">采样间隔 1 s · 保留 30 分钟 · CPU 为整机占比</span>
    </div>
    <el-table :data="procPickRows" v-loading="procPickLoading" size="small" row-key="pid" max-height="380">
      <el-table-column prop="pid" label="PID" width="82" />
      <el-table-column label="进程" min-width="180" show-overflow-tooltip>
        <template #default="{ row }">
          <b>{{ row.comm }}</b><span class="sub">{{ row.user }}</span>
        </template>
      </el-table-column>
      <el-table-column label="CPU（整机）" width="110" align="right">
        <template #default="{ row }">
          <span class="num">{{ (Number(row.cpu_pct || 0) / Math.max(1, Number(sys && sys.cpu_count) || 1)).toFixed(1) }}%</span>
        </template>
      </el-table-column>
      <el-table-column label="内存" width="100" align="right">
        <template #default="{ row }"><span class="num">{{ kbText(row.rss_kb) }}</span></template>
      </el-table-column>
      <el-table-column label="加入监控" width="168">
        <template #default="{ row }">
          <el-checkbox :model-value="hasProcSeries(row.pid, 'cpu') || isProcPicked(row.pid, 'cpu')"
                       :disabled="hasProcSeries(row.pid, 'cpu')"
                       :title="hasProcSeries(row.pid, 'cpu') ? '已添加，删除请到采样配置' : ''"
                       @change="(v) => toggleProcPick(row, 'cpu', v)">CPU</el-checkbox>
          <el-checkbox :model-value="hasProcSeries(row.pid, 'mem') || isProcPicked(row.pid, 'mem')"
                       :disabled="hasProcSeries(row.pid, 'mem')"
                       :title="hasProcSeries(row.pid, 'mem') ? '已添加，删除请到采样配置' : ''"
                       @change="(v) => toggleProcPick(row, 'mem', v)">内存</el-checkbox>
          <span v-if="hasProcSeries(row.pid, 'cpu') && hasProcSeries(row.pid, 'mem')" class="added">已添加</span>
        </template>
      </el-table-column>
      <template #empty><div class="muted">{{ procPickErr || '没有匹配的进程' }}</div></template>
    </el-table>
    <template #footer>
      <el-button @click="procPickOpen = false">取消</el-button>
      <el-button type="primary" :disabled="!procPickPick.length" @click="addProcMetrics">
        添加{{ procPickPick.length ? ' ' + procPickPick.length + ' 项' : '' }}
      </el-button>
    </template>
  </el-dialog>


</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { MONITOR_VIEWS } from '@/shared/device-nav.js'
import { can } from '@/shared/store.js'
import { cssColor, kbText } from '@/shared/utils.js'
import {
  dropSeries, pullSeriesPoint, seriesPoints as storePoints,
} from '@/shared/metrics.js'

// 监控面板：采样曲线与采样配置，数据与弹窗都留在组件内，
// 父组件只提供设备、是否当前页签，以及 sysinfo。
const props = defineProps({
  devid: { type: String, required: true },
  active: { type: Boolean, default: false },
  isLocal: { type: Boolean, default: false },
  isPhone: { type: Boolean, default: false },
  // 指标候选与 sysinfo 都从父组件来，不再单独查
  sysinfo: { type: Object, default: () => ({}) },
  // 监控子页（曲线 / 采样配置）由 URL 决定；默认曲线不写进 URL
  sub: { type: String, default: '' },
})
const emit = defineEmits(['state', 'sub'])

const devid = computed(() => props.devid)
const agentBase = computed(() => '/api/v1/agents/' + encodeURIComponent(props.devid))
const sys = computed(() => props.sysinfo || {})
const isLocal = computed(() => props.isLocal)
const isPhone = computed(() => props.isPhone)
const canMetricEdit = computed(() => !isLocal.value && can('device.metrics.write'))

const seriesCfg = ref([])
const enabledCfg = computed(() => seriesCfg.value.filter((c) => c.enabled))
const unsyncedCount = computed(() => seriesCfg.value.filter((c) => c.enabled && !c.synced).length)
const selected = ref([])
// 上一次选择：用来判断 chip 是被勾上还是被取消，取消进程指标要停采样
const pickedRef = ref([])
const seriesSelectRef = ref(null)
const pullAt = reactive({})
const sampleAuto = ref(false)
let sampleTimer = null
const metricTable = ref(null)

const percentEl = ref(null)
const loadEl = ref(null)
const rateEl = ref(null)
const tempEl = ref(null)
const procCpuEl = ref(null)
const procMemEl = ref(null)
const charts = {}
// chart.js 只在真正要画曲线时加载，概览首屏不背这块代码
let ChartCtor = null
let chartLoading = null
let chartSeq = 0

function loadChart() {
  if (ChartCtor) return Promise.resolve(ChartCtor)
  if (!chartLoading) {
    chartLoading = import('chart.js/auto')
      .then((m) => (ChartCtor = m.default))
      .catch(() => { chartLoading = null; return null })
  }
  return chartLoading
}

const monitorView = ref(props.sub === 'metric' ? 'metric' : 'series')
// 当前子页：series 曲线 / metric 采样配置
const tab = ref('series')

function setMonitorView(v) {
  monitorView.value = v === 'metric' ? 'metric' : 'series'
  tab.value = monitorView.value
  if (monitorView.value === 'series') refreshSeriesView()
}

// URL 是子页的唯一来源：前进/后退改 ?sub= 时同步分段控件
watch(() => props.sub, (v) => {
  const next = v === 'metric' ? 'metric' : 'series'
  if (next === monitorView.value) return
  monitorView.value = next
  tab.value = next
  if (next === 'series') refreshSeriesView()
})

watch(monitorView, (v) => {
  const want = v === 'metric' ? 'metric' : ''
  if (want !== (props.sub || '')) emit('sub', want)
})

const obsTab = ref('series')

const addMetricOpen = ref(false)
const addMetricPick = ref([])
const procPickOpen = ref(false)
const procPickQuery = ref('')
const procPickRows = ref([])
const procPickLoading = ref(false)
const procPickPick = ref([])
const procPickErr = ref('')
// pid -> comm：刚加入的进程还没采到点时，chip/图例先用弹窗里的进程名
const procNames = reactive({})
let procPullTimer = null

const metricPage = ref(1)
const metricPer = ref(10)
const metricPageRows = computed(() => seriesCfg.value.slice((metricPage.value - 1) * metricPer.value, metricPage.value * metricPer.value))
watch(() => seriesCfg.value.length, () => {
  const clamp = (page, total, per) => Math.max(1, Math.min(page, Math.ceil(total / per) || 1))
  metricPage.value = clamp(metricPage.value, seriesCfg.value.length, metricPer.value)
})
const addCandidates = computed(() => {
  const existing = new Set(seriesCfg.value.map((c) => c.series))
  const out = ['cpu', 'mem', 'load', 'temp']
  ;((sys.value && sys.value.nics) || []).forEach((n) => { if (n.name) out.push('net:' + n.name) })
  const paths = new Set()
  ;((sys.value && sys.value.serial) || []).forEach((s) => paths.add(s.path))
  paths.forEach((p) => {
    const b = String(p).split('/').pop()
    if (b && b.startsWith('tty')) out.push('serial:' + b)
  })
  return [...new Set(out)].filter((x) => !existing.has(x))
})

// ---------------------------------------------------------------- 概览

function procSeriesParts(name) {
  const m = /^proc:(\d+):(cpu|mem)$/.exec(String(name || ''))
  return m ? { pid: m[1], kind: m[2] } : null
}
function unitHasPoints(u) {
  return selected.value.some((s) => unitOf(s) === u && seriesPoints(s).length > 0)
}

function seriesLabel(name) {
  const p = procSeriesParts(name)
  if (!p) return name
  const pts = seriesPoints(name)
  let comm = procNames[p.pid] || ''
  for (let i = pts.length - 1; i >= 0; i--) {
    if (pts[i] && pts[i].name) { comm = String(pts[i].name); break }
  }
  return (comm ? comm + '[' + p.pid + ']' : 'PID ' + p.pid) + (p.kind === 'cpu' ? ' CPU' : ' 内存')
}
function unitOf(name) {
  const p = procSeriesParts(name)
  // 进程曲线单独一张图，避免被系统内存的 50% 压成贴底的直线
  if (p) return p.kind === 'cpu' ? 'proc-cpu' : 'proc-mem'
  if (name === 'cpu' || name === 'mem') return 'percent'
  if (name === 'load') return 'load'
  if (name === 'temp') return 'temp'
  return 'rate'
}
function unitLabel(name) {
  return {
    percent: '百分比', load: '负载', rate: '速率', temp: '温度',
    'proc-cpu': 'CPU %', 'proc-mem': '内存 %',
  }[unitOf(name)]
}
function hasUnit(u) {
  return selected.value.some((s) => unitOf(s) === u)
}
function dur(c) {
  const sec = (Number(c.interval_sec) || 1) * (Number(c.points) || 0)
  if (sec >= 3600) return (sec / 3600).toFixed(sec % 3600 ? 1 : 0) + ' h'
  if (sec >= 60) return Math.round(sec / 60) + ' m'
  return sec + ' s'
}
function metricHint(row) {
  if (!row.enabled) return '已禁用，不参与采样'
  return row.synced ? '已下发并确认' : '已下发，等待 agent 确认'
}


async function fetchSeriesCfg() {
  try {
    const list = await Api.get(agentBase.value + '/metrics/series/config')
    seriesCfg.value = Array.isArray(list) ? list : []
  } catch (e) {
    seriesCfg.value = []
  }
}

function seriesSelKey() {
  return 'rtunnel.device.series.' + (devid.value || 'local')
}

// 进程指标是用户显式添加的，默认就要显示；其它指标没有选择记录时仍只默认 cpu/mem
function pickSeries() {
  const enabled = enabledCfg.value.map((c) => c.series)
  const prefer = enabled.filter((s) => s === 'cpu' || s === 'mem' || s.startsWith('proc:'))
  selected.value = prefer.length ? prefer : enabled.slice(0, 1)
  pickedRef.value = [...selected.value]
}

function loadSeriesSelection() {
  const enabled = enabledCfg.value.map((c) => c.series)
  let saved = null
  try { saved = JSON.parse(localStorage.getItem(seriesSelKey()) || 'null') } catch (e) { saved = null }
  if (!Array.isArray(saved)) return false
  const keep = saved.filter((s) => enabled.includes(s))
  if (!keep.length) return false
  selected.value = [...new Set(keep)]
  pickedRef.value = [...selected.value]
  return true
}

function saveSeriesSelection() {
  try { localStorage.setItem(seriesSelKey(), JSON.stringify(selected.value)) } catch (e) { /* ignore */ }
}

function syncSeriesSelection() {
  const enabled = enabledCfg.value.map((c) => c.series)
  selected.value = selected.value.filter((s) => enabled.includes(s))
  if (!selected.value.length) pickSeries()
  pickedRef.value = [...selected.value]
  saveSeriesSelection()
}

function seriesPoints(name) {
  return storePoints(devid.value, name)
}

function valueArray(name, points) {
  if (unitOf(name) !== 'rate') {
    return points.map((p) => [Number(p.ts), Number(p.v) || 0])
  }
  let prx = 0
  let ptx = 0
  let pts = 0
  const rx = []
  const tx = []
  points.forEach((p) => {
    const t = Number(p.ts) || 0
    const dt = pts ? Math.max(1, t - pts) / 1000 : 1
    rx.push([t, pts ? Math.max(0, (Number(p.rx) - prx) / dt) : 0])
    tx.push([t, pts ? Math.max(0, (Number(p.tx) - ptx) / dt) : 0])
    prx = Number(p.rx) || 0
    ptx = Number(p.tx) || 0
    pts = t
  })
  return { rx, tx }
}

async function pullSeriesNames(names, full) {
  await Promise.all(names.map((name) => pullSeriesPoint(agentBase.value, devid.value, name, full)))
}

async function pullSeries(full) {
  const names = selected.value.filter(Boolean)
  if (!names.length) {
    renderCharts()
    return
  }
  await pullSeriesNames(names, full)
  const now = Date.now()
  names.forEach((n) => { pullAt[n] = now })
  await nextTick()
  renderCharts()
}

// 取消进程指标 chip 等于停止该进程采样：下发 enabled=false，agent 会同时清掉
// 环形缓冲和 CPU 增量状态。系统指标是设备基础采样，取消只隐藏曲线。
async function setProcSampling(names, enable) {
  const wanted = (names || []).filter((s) => String(s).startsWith('proc:'))
  if (!wanted.length) return false
  let dirty = false
  const list = seriesCfg.value.map((c) => {
    if (!wanted.includes(c.series) || !!c.enabled === enable) return c
    dirty = true
    return Object.assign({}, c, { enabled: enable })
  })
  if (!dirty) return false
  try {
    await putSeriesConfig(list)
  } catch (e) {
    ElMessage.error((enable ? '恢复' : '停止') + '进程采样失败：' + e.message)
    return false
  }
  await fetchSeriesCfg()
  if (!enable) {
    // 只清曲线数据；进程名保留，采样配置里还能认出是哪一项
    wanted.forEach((s) => {
      dropSeries(devid.value, s)
      delete pullAt[s]
    })
  }
  return true
}

async function onSeriesPick(val) {
  const next = Array.isArray(val) ? val.slice() : selected.value.slice()
  const prev = pickedRef.value
  const removed = prev.filter((s) => !next.includes(s))
  const added = next.filter((s) => !prev.includes(s))
  pickedRef.value = next
  saveSeriesSelection()
  // 本地页没有写接口，chip 只控制显示，不改设备采样
  if (canMetricEdit.value) {
    if (await setProcSampling(removed, false)) ElMessage.success('已停止进程采样并释放缓存')
    await setProcSampling(added, true)
  }
  await pullSeries(true)
}

function selectAllSeries() {
  selected.value = enabledCfg.value.map((c) => c.series)
  pickedRef.value = [...selected.value]
  saveSeriesSelection()
  pullSeries(true)
}

async function clearSeries() {
  const prev = pickedRef.value
  selected.value = []
  pickedRef.value = []
  saveSeriesSelection()
  if (canMetricEdit.value && await setProcSampling(prev, false)) ElMessage.success('已停止进程采样并释放缓存')
  renderCharts()
}

function onSampleAuto() {
  stopSample()
  if (sampleAuto.value) sampleTimer = setInterval(sampleTick, 1000)
}

async function sampleTick() {
  if (!sampleAuto.value || document.hidden) return
  const now = Date.now()
  const due = selected.value.filter((name) => {
    const cfg = seriesCfg.value.find((c) => c.series === name)
    if (!cfg) return false
    return now - (pullAt[name] || 0) >= Math.max(1, Number(cfg.interval_sec) || 5) * 1000
  })
  if (!due.length) return
  due.forEach((n) => { pullAt[n] = now })
  await pullSeriesNames(due, false)
  renderCharts()
}

function stopSample() {
  if (sampleTimer) {
    clearInterval(sampleTimer)
    sampleTimer = null
  }
}

// 每次画图时读一次变量；主题切换会发 rt-theme 事件触发重画
function palette() {
  return [
    cssColor('--chart-cpu', '#4a9eff'),
    cssColor('--chart-mem', '#f5a623'),
    cssColor('--chart-ok', '#57ab5a'),
    cssColor('--chart-alt', '#b083f0'),
    cssColor('--chart-danger', '#e5534b'),
  ]
}

async function renderCharts() {
  const unitsAll = ['percent', 'load', 'rate', 'temp', 'proc-cpu', 'proc-mem']
  const groups = { percent: [], load: [], rate: [], temp: [], 'proc-cpu': [], 'proc-mem': [] }
  selected.value.forEach((s) => groups[unitOf(s)].push(s))
  const els = {
    percent: percentEl.value, load: loadEl.value, rate: rateEl.value, temp: tempEl.value,
    'proc-cpu': procCpuEl.value, 'proc-mem': procMemEl.value,
  }
  const units = unitsAll.filter((u) => els[u] && groups[u].length)
  if (!units.length) {
    chartSeq++
    for (const unit of unitsAll) {
      if (charts[unit]) {
        charts[unit].destroy()
        delete charts[unit]
      }
    }
    return
  }
  const seq = ++chartSeq
  const Chart = await loadChart()
  // 加载期间又触发了新的绘制，交给最后一次
  if (!Chart || seq !== chartSeq) return
  for (const unit of units) {
    const el = els[unit]
    if (charts[unit]) {
      charts[unit].destroy()
      delete charts[unit]
    }
    const tsSet = new Set()
    const data = {}
    groups[unit].forEach((name) => {
      const v = valueArray(name, seriesPoints(name))
      data[name] = v
      if (Array.isArray(v)) v.forEach((x) => tsSet.add(x[0]))
      else {
        v.rx.forEach((x) => tsSet.add(x[0]))
        v.tx.forEach((x) => tsSet.add(x[0]))
      }
    })
    const labels = [...tsSet].sort((a, b) => a - b)
    const idx = new Map(labels.map((t, i) => [t, i]))
    const put = (arr) => {
      const out = new Array(labels.length).fill(null)
      arr.forEach((x) => {
        const i = idx.get(x[0])
        if (i !== undefined) out[i] = x[1]
      })
      return out
    }
    const datasets = []
    const colors = palette()
    groups[unit].forEach((name, si) => {
      const color = colors[si % colors.length]
      const v = data[name]
      if (Array.isArray(v)) {
        datasets.push({
          label: seriesLabel(name), data: put(v), borderColor: color, backgroundColor: color + '1f',
          borderWidth: 2, pointRadius: 0, fill: true, tension: 0.2,
        })
      } else {
        datasets.push({ label: seriesLabel(name) + ' RX', data: put(v.rx), borderColor: color, borderWidth: 2, pointRadius: 0 })
        datasets.push({
          label: seriesLabel(name) + ' TX', data: put(v.tx), borderColor: color, borderDash: [4, 3],
          borderWidth: 2, pointRadius: 0,
        })
      }
    })
    charts[unit] = new Chart(el.getContext('2d'), {
      type: 'line',
      data: {
        labels: labels.map((t) => new Date(t).toLocaleTimeString('zh-CN', { hour12: false })),
        datasets,
      },
      options: {
        animation: false,
        responsive: true,
        maintainAspectRatio: false,
        interaction: { mode: 'index', intersect: false },
        plugins: { legend: { display: true, labels: { boxWidth: 10 } } },
        scales: { x: { display: false }, y: { beginAtZero: true, ticks: { maxTicksLimit: 4 } } },
      },
    })
  }
}


function onMetricSize(size) {
  metricPer.value = Number(size) || 10
  metricPage.value = 1
}

function refreshSeriesView() {
  nextTick(() => { renderCharts() })
}

function onObsTab(name) {
  // 切回曲线时 canvas 可能刚从 display:none 恢复，尺寸为 0，需要重画
  if (name === 'series') {
    refreshSeriesView()
  }
}


function onMetricRow(row) {
  metricTable.value && metricTable.value.toggleRowExpansion(row)
}

function putSeriesConfig(list) {
  return Api.put(agentBase.value + '/metrics/series/config',
    list.map((c) => ({
      series: c.series,
      enabled: !!c.enabled,
      interval_sec: Number(c.interval_sec) || 5,
      points: Number(c.points) || 720,
    })))
}

async function saveMetricList(list) {
  try {
    await putSeriesConfig(list)
    await fetchSeriesCfg()
    syncSeriesSelection()
    await pullSeries(true)
    ElMessage.success('采样配置已下发')
    return true
  } catch (e) {
    ElMessage.error('保存失败：' + e.message)
    return false
  }
}

async function saveMetricRow(row) {
  await saveMetricList(seriesCfg.value.map((c) => (c.series === row.series ? row : c)))
}

async function toggleMetric(row, v) {
  row.enabled = v
  await saveMetricList(seriesCfg.value.map((c) => (c.series === row.series ? Object.assign({}, c, { enabled: v }) : c)))
}

async function deleteMetric(row) {
  try {
    await ElMessageBox.confirm('确定删除指标 ' + seriesLabel(row.series) + '？', '删除指标', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch (e) { return }
  await saveMetricList(seriesCfg.value.filter((c) => c.series !== row.series))
}

async function cancelMetric() {
  await fetchSeriesCfg()
  syncSeriesSelection()
}

function procSeriesName(pid, kind) {
  return 'proc:' + pid + ':' + kind
}
function hasProcSeries(pid, kind) {
  return seriesCfg.value.some((c) => c.series === procSeriesName(pid, kind))
}
function isProcPicked(pid, kind) {
  return procPickPick.value.includes(procSeriesName(pid, kind))
}

function openProcPick() {
  seriesSelectRef.value && seriesSelectRef.value.blur()
  procPickOpen.value = true
  procPickQuery.value = ''
  procPickPick.value = []
  procPickErr.value = ''
  loadProcPick()
}

async function loadProcPick() {
  if (!can('device.proc.read')) {
    procPickRows.value = []
    procPickErr.value = '当前账号没有进程读取权限'
    return
  }
  procPickLoading.value = true
  procPickErr.value = ''
  try {
    const q = encodeURIComponent(procPickQuery.value.trim())
    const r = await Api.get(agentBase.value + '/procs?sort=cpu&dir=-1&q=' + q +
      '&kernel=0&page=1&page_size=50')
    procPickRows.value = (r && r.entries) || []
  } catch (e) {
    procPickRows.value = []
    procPickErr.value = '进程列表加载失败：' + e.message
  } finally {
    procPickLoading.value = false
  }
}

function toggleProcPick(row, kind, v) {
  if (hasProcSeries(row.pid, kind)) return
  if (row.comm) procNames[row.pid] = row.comm
  const name = procSeriesName(row.pid, kind)
  const set = new Set(procPickPick.value)
  if (v) set.add(name)
  else set.delete(name)
  procPickPick.value = [...set]
}

async function addProcMetrics() {
  const picked = procPickPick.value.filter(Boolean)
  if (!picked.length) return
  // 进程曲线默认 1 s 一个点、保留 30 分钟，够看清尖峰
  const list = seriesCfg.value.concat(picked.map((s) => ({
    series: s, enabled: true, interval_sec: 1, points: 1800,
  })))
  procPickOpen.value = false
  if (!(await saveMetricList(list))) return
  selected.value = [...new Set(selected.value.concat(picked))]
  pickedRef.value = [...selected.value]
  saveSeriesSelection()
  await pullSeries(true)
  // 下发后 agent 要等下一个采样点；补拉两次，曲线不用等用户点“全量”
  if (procPullTimer) clearTimeout(procPullTimer)
  procPullTimer = setTimeout(async () => {
    procPullTimer = null
    if (!props.active) return
    await pullSeries(false)
    procPullTimer = setTimeout(() => {
      procPullTimer = null
      if (props.active) pullSeries(false)
    }, 3000)
  }, 2200)
}

function openAddMetric() {
  addMetricPick.value = []
  addMetricOpen.value = true
}

async function addMetrics() {
  const picked = addMetricPick.value
  if (!picked.length) return
  const list = seriesCfg.value.concat(picked.map((s) => ({ series: s, enabled: true, interval_sec: 5, points: 720 })))
  addMetricOpen.value = false
  await saveMetricList(list)
}


// ---------------------------------------------------------------- 生命周期
let ready = false

function emitState() {
  // 父组件的「导出 JSON」需要这份采样配置，回传引用即可
  emit('state', { series: seriesCfg.value })
}

async function activate() {
  if (!ready) {
    ready = true
    await fetchSeriesCfg()
    if (!loadSeriesSelection()) pickSeries()
    emitState()
  }
  tab.value = monitorView.value
  if (tab.value === 'metric') {
    refreshSeriesView()
    return
  }
  await pullSeries(true)
  if (sampleAuto.value) onSampleAuto()
}

// 父组件的「刷新 / 自动刷新」只拉设备快照；监控页要在自己的采样间隔之外再补一次
function refresh(silent) {
  if (!props.active || tab.value !== 'series') return Promise.resolve()
  return pullSeries(!silent)
}
defineExpose({ refresh })

watch(() => props.active, (on) => {
  if (!on) {
    stopSample()
    return
  }
  activate()
})

watch(seriesCfg, emitState)

// 深浅色/主题色切换后重画曲线；canvas 不会自己跟 CSS 变量走
function onThemeChange() {
  renderCharts()
}

onMounted(() => {
  window.addEventListener('rt-theme', onThemeChange)
  if (props.active) activate()
})
onBeforeUnmount(() => {
  window.removeEventListener('rt-theme', onThemeChange)
  stopSample()
  if (procPullTimer) { clearTimeout(procPullTimer); procPullTimer = null }
  Object.values(charts).forEach((c) => { try { c.destroy() } catch (e) { /* 已销毁 */ } })
})
</script>

<style scoped>
.monitor-switch { margin-bottom: 12px; }

.feat-tabs.hide-nav > :deep(.el-tabs__header) { display: none; }
.feat-tabs.hide-nav :deep(.el-tabs__content) { padding-top: 0; }

.chart-box { margin-top: 12px; height: 200px; position: relative; display: flex; flex-direction: column; }
.chart-title { flex: none; font-size: 12px; color: var(--el-text-color-secondary); margin-bottom: 4px; }
.chart-box canvas { flex: 1 1 auto; min-height: 0; }
.chart-empty {
  position: absolute; left: 0; right: 0; top: 30px; bottom: 0;
  display: flex; align-items: center; justify-content: center;
  font-size: 12px; color: var(--el-text-color-secondary); pointer-events: none;
}
.series-bar { display: flex; align-items: flex-start; gap: 10px; margin: 0 0 12px; }
.series-label { flex: none; font-size: 12px; line-height: 30px; color: var(--el-text-color-secondary); }
.series-select { flex: 1; min-width: 0; }
.series-pop-head { margin-bottom: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.series-pop-actions { display: flex; justify-content: flex-end; gap: 4px; }
.series-tip { margin: -4px 0 10px; font-size: 12px; color: var(--el-text-color-secondary); }
.proc-pick-query { width: 240px; }
.added { margin-left: 6px; font-size: 11px; color: var(--el-text-color-secondary); }

.sub { margin-left: 6px; font-size: 11px; color: var(--el-text-color-secondary); }
.num { font-variant-numeric: tabular-nums; }
.grow { flex: 1; }
.sync { font-size: 12px; }
.sync::before {
  content: '';
  display: inline-block;
  width: 6px;
  height: 6px;
  border-radius: 50%;
  margin-right: 6px;
  vertical-align: 1px;
  background: var(--el-text-color-placeholder);
}
.sync.ok::before { background: var(--el-color-success); }
.sync.warn::before { background: var(--el-color-warning); }
.sync.off::before { background: var(--el-text-color-placeholder); }

.metric-edit { padding: 6px 12px 12px 42px; }
.metric-form { max-width: 560px; }
.metric-form .vlabel { width: 96px; }
.metric-card { padding: 2px 0; }
.metric-card-top { display: flex; align-items: center; gap: 6px; }
.metric-card-meta { margin-top: 3px; font-size: 12px; color: var(--el-text-color-secondary); }
.metric-card-sub { display: flex; align-items: center; gap: 8px; }
.metric-card-sub .sync { flex: none; }

.cand-list { display: flex; flex-direction: column; gap: 4px; }

@media (max-width: 599px) {
  .metric-edit { padding-left: 12px; }
  .series-bar { gap: 8px; }
  .series-label { line-height: 28px; }
  .row-edit-table :deep(.el-table__body colgroup col:first-child),
  .row-edit-table :deep(.el-table__header colgroup col:first-child) { width: 30px !important; }
  .row-edit-table :deep(.el-table__expand-column) { width: 30px !important; padding: 0 !important; vertical-align: top; }
  .row-edit-table :deep(.el-table__expand-column .cell) { display: flex; align-items: flex-start; justify-content: center; width: 30px; padding: 8px 0 0; }
  .row-edit-table :deep(.el-table__expand-icon) { margin-top: 0; }
}
</style>

<template>
  <div class="panel">
    <div class="panel-head">
      <el-button text class="back" @click="back">
        <el-icon><ArrowLeft /></el-icon>返回
      </el-button>
      <h2>{{ item.name || id }}</h2>
      <el-tag size="small" effect="plain" class="pd-id">{{ item.id || id }}</el-tag>
      <span class="spacer" />
      <el-button :disabled="!canWrite || !latest" @click="deploy()">部署…</el-button>
      <el-button :disabled="!latest" @click="download(latest)">下载最新版</el-button>
      <el-button :loading="loading" @click="load">刷新</el-button>
    </div>

    <div v-if="item.description" class="pd-desc">{{ item.description }}</div>

    <div class="pd-meta">
      <template v-if="latest">
        <el-tag size="small" type="success" effect="plain">最新 {{ latest.version }}</el-tag>
        <span class="mono">{{ latest.arch }}</span>
        <span>{{ bytes(latest.size) }}</span>
        <span class="muted">{{ fmtTime(latest.mtime_ms) }}</span>
      </template>
      <span class="muted">{{ versionCount }} 个版本 · {{ versions.length }} 个构建</span>
    </div>

    <el-tabs v-model="tab" class="pd-tabs">
      <el-tab-pane label="版本" name="ver">
        <div class="pd-ver-bar">
          <span class="muted">{{ shownVersions.length }} 个构建</span>
          <el-select v-if="archs.length > 1" v-model="archFilter" size="small" class="pd-arch">
            <el-option label="全部架构" value="__all" />
            <el-option v-for="a in archs" :key="a" :label="a" :value="a" />
          </el-select>
          <span class="spacer" />
          <el-button size="small" :loading="cmp.busy" @click="compareDevices">对比设备版本</el-button>
        </div>
        <el-table :data="pagedVersions" v-loading="loading" size="small" class="pd-table">
          <el-table-column label="版本" :width="isPhone ? 0 : 150">
            <template #default="{ row }">
              <span class="mono">{{ row.version }}</span>
              <el-tag v-if="row === versions[0]" size="small" type="success"
                      effect="plain" class="pd-latest">最新</el-tag>
              <div v-if="isPhone" class="pd-cell-sub">
                <div class="pd-cell-line">
                  <span class="mono">{{ row.arch }}</span>
                  <span>{{ bytes(row.size) }}</span>
                  <span class="muted">{{ fmtTime(row.mtime_ms) }}</span>
                </div>
                <div v-if="row.changelog" class="pd-cell-desc">{{ row.changelog }}</div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="架构" width="90">
            <template #default="{ row }"><span class="mono">{{ row.arch }}</span></template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="大小" width="92">
            <template #default="{ row }">{{ bytes(row.size) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="更新时间" width="150">
            <template #default="{ row }">{{ fmtTime(row.mtime_ms) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="changelog" label="变更记录" min-width="140"
                           show-overflow-tooltip />
          <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 220">
            <template #default="{ row }">
              <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onVerAction(c, row)">
                <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                <template #dropdown>
                  <el-dropdown-menu>
                    <el-dropdown-item command="doc" :disabled="!row.doc">说明</el-dropdown-item>
                    <el-dropdown-item command="download">下载</el-dropdown-item>
                    <el-dropdown-item command="deploy" :disabled="!canWrite">部署…</el-dropdown-item>
                    <el-dropdown-item command="remove" :disabled="!canWrite" divided>删除版本</el-dropdown-item>
                  </el-dropdown-menu>
                </template>
              </el-dropdown>
              <template v-else>
                <el-button link type="primary" size="small" :disabled="!row.doc"
                           @click="openDoc(row)">说明</el-button>
                <el-button link type="primary" size="small" @click="download(row)">下载</el-button>
                <el-button link type="primary" size="small" :disabled="!canWrite"
                           @click="deploy(row)">部署…</el-button>
                <el-button link type="danger" size="small" :disabled="!canWrite"
                           @click="removeVer(row)">删除</el-button>
              </template>
            </template>
          </el-table-column>
          <template #empty><el-empty description="没有版本" :image-size="54" /></template>
        </el-table>

        <div v-if="shownVersions.length > verPer" class="list-pager">
          <el-pagination v-model:current-page="verPage" :page-size="verPer" :total="shownVersions.length"
                         layout="prev, pager, next, total" background />
        </div>
      </el-tab-pane>

      <el-tab-pane label="说明" name="doc">
        <div class="pd-doc-bar">
          <el-select v-model="docVer" size="small" class="w200" @change="loadDoc">
            <el-option v-for="v in versions" :key="v.version + v.arch"
                       :label="v.version + ' · ' + v.arch" :value="v.version + '|' + v.arch" />
          </el-select>
          <span class="muted">仅列出入库时带 Markdown 的版本</span>
        </div>
        <MarkdownView v-if="doc.text" :source="doc.text" />
        <el-empty v-else description="该版本没有说明文档" :image-size="54" />
      </el-tab-pane>

      <el-tab-pane name="jobs">
        <template #label>
          <span>部署记录<el-badge v-if="activeJobs" :value="activeJobs" type="warning" class="pd-badge" /></span>
        </template>
        <div class="pd-jobs-bar">
          <span class="muted">{{ jobs.length }} 条 · 进行中 {{ activeJobs }}</span>
          <span class="spacer" />
          <el-button size="small" :loading="jobLoading" @click="loadJobs">刷新</el-button>
        </div>
        <el-table :data="pagedJobs" v-loading="jobLoading" size="small" class="pd-table">
          <el-table-column label="设备" min-width="140">
            <template #default="{ row }">
              <div class="mono">{{ row.devid }}</div>
              <div v-if="isPhone" class="pd-cell-sub">
                <div class="pd-cell-line">
                  <span>{{ actionLabel(row.action) }}</span>
                  <span class="muted">{{ row.version }}</span>
                  <span class="muted">{{ fmtTime(row.finished_ms || row.started_ms || row.created_ms) }}</span>
                </div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="动作" width="110">
            <template #default="{ row }">{{ actionLabel(row.action) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="版本" width="140">
            <template #default="{ row }">
              <span class="mono">{{ row.version || '—' }}</span>
              <span v-if="row.arch" class="muted"> · {{ row.arch }}</span>
            </template>
          </el-table-column>
          <el-table-column label="状态" :width="isPhone ? 96 : 110">
            <template #default="{ row }">
              <el-tag size="small" :type="statusType(row.status)">{{ statusLabel(row.status, row.phase) }}</el-tag>
              <div v-if="isPhone && row.error" class="pd-cell-err">{{ jobError(row.error) }}</div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="错误" min-width="140" show-overflow-tooltip>
            <template #default="{ row }">
              <span v-if="row.error">{{ jobError(row.error) }}</span>
              <span v-else class="muted">—</span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="时间" width="150">
            <template #default="{ row }">{{ fmtTime(row.finished_ms || row.started_ms || row.created_ms) }}</template>
          </el-table-column>
          <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 130">
            <template #default="{ row }">
              <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onJobAction(c, row)">
                <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                <template #dropdown>
                  <el-dropdown-menu>
                    <el-dropdown-item v-if="row.status === 'success'" command="open">查看界面</el-dropdown-item>
                    <el-dropdown-item v-if="isFailed(row.status)" command="retry">重试</el-dropdown-item>
                  </el-dropdown-menu>
                </template>
              </el-dropdown>
              <template v-else>
                <el-button v-if="row.status === 'success'" link type="primary" size="small"
                           @click="openDevicePlugin(row)">查看界面</el-button>
                <el-button v-if="isFailed(row.status)" link type="primary" size="small"
                           :disabled="!canWrite" @click="retryJob(row)">重试</el-button>
              </template>
            </template>
          </el-table-column>
          <template #empty><el-empty description="这个插件还没有部署记录" :image-size="54" /></template>
        </el-table>

        <div v-if="jobs.length > jobPer" class="list-pager">
          <el-pagination v-model:current-page="jobPage" :page-size="jobPer" :total="jobs.length"
                         layout="prev, pager, next, total" background />
        </div>
      </el-tab-pane>
    </el-tabs>

    <el-dialog v-model="cmp.open" :title="'设备上的 ' + (item.name || id)" :width="isPhone ? '94%' : '680px'">
      <div class="pd-cmp-bar">
        <span class="muted">{{ cmp.summary }}</span>
        <span class="spacer" />
        <el-button size="small" :loading="cmp.busy" @click="compareDevices">重新对比</el-button>
      </div>
      <el-table :data="cmp.rows" v-loading="cmp.busy" size="small" class="pd-table">
        <el-table-column label="设备" min-width="150">
          <template #default="{ row }">
            <div class="mono">{{ row.devid }}</div>
            <div v-if="isPhone" class="pd-cell-sub">
              <div class="pd-cell-line">
                <span class="mono">{{ row.cur || '未安装' }}</span>
              </div>
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="当前版本" width="140">
          <template #default="{ row }">
            <span class="mono">{{ row.cur || '—' }}</span>
          </template>
        </el-table-column>
        <el-table-column label="状态" width="110">
          <template #default="{ row }">
            <el-tag size="small" :type="cmpTagType(row.state)">{{ row.state }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 74 : 110">
          <template #default="{ row }">
            <el-button link type="primary" size="small"
                       :disabled="!canWrite || !row.online || !latest"
                       @click="deployTo(row)">部署…</el-button>
          </template>
        </el-table-column>
        <template #empty><el-empty description="没有可对比的设备" :image-size="54" /></template>
      </el-table>
    </el-dialog>

    <DeployDialog ref="deployDlg" @created="onDeployed" />
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { usePaged } from '@/shared/usePaged.js'
import { bytesIec as bytes, timeShort as fmtTime, cmpVersion } from '@/shared/utils.js'
import { can } from '@/shared/store.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import MarkdownView from '@/components/MarkdownView.vue'
import DeployDialog from '@/components/plugin/DeployDialog.vue'
import {
  actionLabel, isDone, isFailed, jobError, statusLabel, statusType,
} from '@/shared/plugin-actions.js'

const route = useRoute()
const router = useRouter()
const { isPhone } = useBreakpoint()

const id = computed(() => String(route.params.id || ''))
const canWrite = computed(() => can('plugin.write'))

const item = ref({})
const versions = ref([])
const loading = ref(false)
const tab = ref('ver')

const docVer = ref('')
const doc = reactive({ text: '' })

const jobs = ref([])
const jobLoading = ref(false)
const deployDlg = ref(null)

const latest = computed(() => versions.value[0] || null)
const versionCount = computed(() => new Set(versions.value.map((v) => v.version)).size)
const activeJobs = computed(() => jobs.value.filter((j) => !isDone(j.status)).length)

// 版本表按架构筛选：同一个插件常有 armv7l/x86_64 两份，混在一起很难找
const archFilter = ref('__all')
const archs = computed(() => Array.from(new Set(versions.value.map((v) => v.arch))).sort())
const shownVersions = computed(() => (archFilter.value === '__all'
  ? versions.value
  : versions.value.filter((v) => v.arch === archFilter.value)))
const { page: verPage, per: verPer, rows: pagedVersions } =
  usePaged(shownVersions, { per: 20, reset: [archFilter] })
const { page: jobPage, per: jobPer, rows: pagedJobs } = usePaged(jobs, { per: 20 })

// 设备版本对比：仓库里是「有什么」，这里回答「谁在用哪一版」
const cmp = reactive({ open: false, busy: false, rows: [], summary: '' })


function stateOf(cur) {
  if (!cur) return '未安装'
  if (!latest.value) return '仓库无版本'
  const d = cmpVersion(cur, latest.value.version)
  if (d === 0) return '已是最新'
  return d < 0 ? '可升级' : '高于仓库'
}

function cmpTagType(state) {
  if (state === '已是最新') return 'success'
  if (state === '可升级') return 'warning'
  if (state === '未安装') return 'info'
  if (state === '读取失败') return 'danger'
  return 'info'
}

function back() {
  router.push({ path: '/plugins' })
}

async function load() {
  loading.value = true
  try {
    const r = await Api.get('/api/v1/plugins/' + encodeURIComponent(id.value))
    item.value = r || {}
    versions.value = (r && r.versions) || []
    if (!docVer.value && versions.value.length) {
      docVer.value = versions.value[0].version + '|' + versions.value[0].arch
    }
    if (!versions.value.length) {
      ElMessage.warning('这个插件已经没有版本了')
      back()
    }
  } catch (e) {
    ElMessage.error('读取插件失败：' + (e.message || e))
  } finally {
    loading.value = false
  }
}

async function loadJobs() {
  jobLoading.value = true
  try {
    const r = await Api.get('/api/v1/plugins/jobs')
    jobs.value = ((r && r.items) || []).filter((j) => j.plugin === id.value)
  } catch (e) {
    jobs.value = []
  } finally {
    jobLoading.value = false
  }
}

function openDoc(v) {
  docVer.value = v.version + '|' + v.arch
  tab.value = 'doc'
  loadDoc()
}

let docSeq = 0
async function loadDoc() {
  const seq = ++docSeq
  const [version, arch] = String(docVer.value || '').split('|')
  doc.text = ''
  if (!version) return
  try {
    const r = await fetch('/api/v1/plugins/' + encodeURIComponent(id.value) + '/doc?version=' +
      encodeURIComponent(version) + '&arch=' + encodeURIComponent(arch),
      { headers: { 'X-Requested-With': 'fetch' } })
    const text = r.ok ? await r.text() : ''
    if (seq === docSeq) doc.text = text
  } catch (e) {
    if (seq === docSeq) doc.text = ''
  }
}

function download(v) {
  if (!v) return
  window.open(v.download, '_blank')
}

function deploy(v) {
  deployDlg.value && deployDlg.value.openWith({ id: id.value, name: item.value.name, versions: versions.value }, v)
}

// 从对比表直接部署到这一台：版本默认最新，用户仍可在对话框里改
function deployTo(row) {
  if (!row || !row.devid) return
  deployDlg.value && deployDlg.value.openWith(
    { id: id.value, name: item.value.name, versions: versions.value }, null, [row.devid])
}

async function compareDevices() {
  cmp.busy = true
  try {
    const [ag, dv] = await Promise.all([
      Api.get('/api/v1/agents').catch(() => []),
      Api.get('/api/v1/devices').catch(() => []),
    ])
    const by = new Map()
    for (const d of dv || []) by.set(d.devid, { devid: d.devid, online: d.online === true })
    // /api/v1/agents 同时列出断线不久的设备（online:false），不能一律当在线
    for (const a of ag || []) by.set(a.devid, { devid: a.devid, online: a.online !== false })
    const rows = Array.from(by.values()).sort((a, b) => (a.devid < b.devid ? -1 : 1))
      .map((d) => ({ ...d, cur: '', state: d.online ? '读取失败' : '离线' }))
    // 只问在线设备；离线/不支持插件的设备不需要发请求
    await Promise.all(rows.filter((r) => r.online).map(async (row) => {
      try {
        const r = await Api.post('/api/v1/agents/' + encodeURIComponent(row.devid) + '/plugin',
          { op: 'plugin_list' })
        const hit = ((r && r.data && r.data.items) || []).find((x) => x.id === id.value)
        if (!hit) { row.state = '未安装'; return }
        row.cur = hit.active_version || hit.version || ''
        row.cur && hit.arch && (row.arch = hit.arch)
        row.state = stateOf(row.cur)
      } catch (e) {
        row.state = '读取失败'
      }
    }))
    cmp.rows = rows
    const n = (s) => rows.filter((r) => r.state === s).length
    cmp.summary = `共 ${rows.length} 台 · 已是最新 ${n('已是最新')} · 可升级 ${n('可升级')}` +
      ` · 未安装 ${n('未安装')} · 离线 ${n('离线')}` +
      (n('读取失败') ? ` · 读取失败 ${n('读取失败')}` : '')
    cmp.open = true
  } finally {
    cmp.busy = false
  }
}

function onDeployed(ev) {
  if (ev && ev.batchId) tab.value = 'jobs'
  loadJobs()
}

async function removeVer(v) {
  try {
    await ElMessageBox.confirm(`删除 ${id.value} ${v.version} (${v.arch})？仓库里的包会被移除。`, '删除版本',
      { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.del('/api/v1/plugins/' + encodeURIComponent(id.value) +
      '?version=' + encodeURIComponent(v.version) + '&arch=' + encodeURIComponent(v.arch))
    ElMessage.success('已删除')
    await load()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}

function onVerAction(cmd, v) {
  if (cmd === 'doc') return openDoc(v)
  if (cmd === 'download') return download(v)
  if (cmd === 'deploy') return deploy(v)
  if (cmd === 'remove') return removeVer(v)
}

function openDevicePlugin(row) {
  if (!row || !row.devid || !row.plugin) return
  router.push({ path: '/agents/' + encodeURIComponent(row.devid),
    query: { tab: 'plugins', plugin: row.plugin } })
}

async function retryJob(row) {
  try {
    const r = await Api.post('/api/v1/plugins/deploy', {
      action: row.action, id: id.value, version: row.version || '', arch: row.arch || '',
      devids: [row.devid],
    })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '提交失败')
    ElMessage.success('已重试 1 台')
    await loadJobs()
  } catch (e) {
    ElMessage.error('重试失败：' + (e.message || e))
  }
}

function onJobAction(cmd, row) {
  if (cmd === 'open') return openDevicePlugin(row)
  if (cmd === 'retry') return retryJob(row)
}

// 切到「说明」页签才取文档：列表打开详情时不该顺带拉一份 Markdown
watch(tab, (t) => {
  if (t === 'doc' && !doc.text) loadDoc()
  if (t === 'jobs') loadJobs()
})

// 列表页用 ?tab= 深链到某个页签（版本 / 说明 / 部署记录）
watch(() => route.query.tab, (t) => {
  if (t && ['ver', 'doc', 'jobs'].includes(String(t))) tab.value = String(t)
})

onMounted(async () => {
  if (route.query.tab) tab.value = String(route.query.tab)
  await load()
  if (tab.value === 'doc') loadDoc()
  if (tab.value === 'jobs') loadJobs()
})
</script>

<style scoped>
.panel-head { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
.panel-head h2 { margin: 0; font-size: 16px; font-weight: 650; }
.panel-head .back { padding-left: 0; }
.spacer { flex: 1; }
.pd-id { font-family: var(--el-font-family-mono, monospace); }
.pd-desc { margin: -4px 0 10px; color: var(--el-text-color-secondary); }
.pd-meta {
  display: flex; align-items: center; flex-wrap: wrap; gap: 8px;
  margin-bottom: 12px; font-size: 12px;
}
.pd-meta .mono { font-family: var(--el-font-family-mono, monospace); }
.pd-tabs { margin-top: 2px; }
.pd-table { width: 100%; }
.pd-latest { margin-left: 6px; }
.pd-doc-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 10px; }
.w200 { width: 200px; }
.pd-jobs-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; }
.pd-ver-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; }
.pd-arch { width: 132px; }
.pd-cmp-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; font-size: 12px; }
.pd-badge { margin-left: 6px; }
.pd-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 2px; }
.pd-cell-line { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; font-size: 12px; }
.pd-cell-desc { font-size: 12px; color: var(--el-text-color-secondary); }
.pd-cell-err { margin-top: 4px; font-size: 12px; color: var(--el-color-danger); word-break: break-all; }
@media (max-width: 599px) {
  .panel-head { gap: 6px; row-gap: 8px; }
  .panel-head h2 { font-size: 15px; }
  .pd-doc-bar { flex-wrap: wrap; }
  .pd-doc-bar .w200 { width: 100%; }
}
</style>

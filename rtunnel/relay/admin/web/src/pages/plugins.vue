<template>
  <div class="panel">
    <div class="panel-head">
      <h2>插件中心</h2>
      <span class="muted">Agent / Relay / Client 插件的仓库、版本与部署</span>
      <span class="spacer" />
      <el-button v-if="canWrite" type="primary" @click="openUpload">上传插件</el-button>
      <el-button @click="reload">刷新</el-button>
    </div>

    <el-tabs v-model="kindTab" class="plg-kind-tabs" @tab-change="onKindChange">
      <el-tab-pane label="Agent 插件" name="agent">
        <el-tabs v-model="tab" class="plg-tabs">
          <el-tab-pane label="插件仓库" name="repo">
            <PluginRepoPane
              ref="agentPane"
              kind="agent"
              :rows="agentRows"
              :loading="loading"
              :can-write="canWrite"
              selectable
              @detail="goDetail"
              @deploy="openDeploy"
              @download="download"
              @batch="openBatch"
              @selection-change="onPaneSelection"
            />
          </el-tab-pane>

          <el-tab-pane name="jobs">
            <template #label>
              <span>部署任务<el-badge v-if="activeJobs" :value="activeJobs" type="warning" class="plg-badge" /></span>
            </template>
            <div class="plg-jobs-bar">
              <el-segmented v-model="jobState" size="small" :options="JOB_STATES" />
              <el-input v-model="jobBatch" size="small" placeholder="批次 ID（可选）" clearable class="w220"
                        @keyup.enter="loadJobs" />
              <el-button size="small" @click="loadJobs">查询</el-button>
              <span class="spacer" />
              <el-button v-if="failedHere.length" size="small" type="danger" plain :disabled="!canWrite"
                         @click="retryFailed">重试失败项（{{ failedHere.length }}）</el-button>
              <span class="muted">{{ jobRows.length }} 条 · 进行中 {{ activeJobs }}</span>
            </div>
            <el-table :data="pagedJobRows" v-loading="jobLoading" size="small" class="plg-table"
                      :span-method="spanBatch">
              <el-table-column v-if="!isPhone" label="批次" width="96">
                <template #default="{ row }">
                  <el-tooltip :content="row.batch_id || '—'" placement="top">
                    <span class="mono muted">{{ (row.batch_id || '').slice(0, 6) }}</span>
                  </el-tooltip>
                  <div v-if="batchCount(row) > 1" class="batch-n">{{ batchCount(row) }} 台</div>
                </template>
              </el-table-column>
              <el-table-column :label="isPhone ? '设备 / 插件' : '设备'" :min-width="isPhone ? 190 : 140">
                <template #default="{ row }">
                  <div class="mono">{{ row.devid }}</div>
                  <template v-if="isPhone">
                    <div class="plg-cell-sub">
                      <div class="plg-cell-line">
                        <span>{{ row.plugin }}</span>
                        <span class="muted">{{ row.version }}</span>
                        <span class="muted">{{ actionLabel(row.action) }}</span>
                      </div>
                      <div class="muted">{{ fmtTime(row.finished_ms || row.started_ms || row.created_ms) }}</div>
                    </div>
                  </template>
                </template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="动作" width="110">
                <template #default="{ row }">{{ actionLabel(row.action) }}</template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="插件" min-width="160">
                <template #default="{ row }">{{ row.plugin }}<span class="muted" v-if="row.version"> · {{ row.version }}</span></template>
              </el-table-column>
              <el-table-column label="状态" :width="isPhone ? 96 : 120">
                <template #default="{ row }">
                  <el-tag size="small" :type="statusType(row.status)">{{ statusLabel(row.status, row.phase) }}</el-tag>
                  <div v-if="isPhone && row.error" class="plg-cell-err">{{ jobError(row.error) }}</div>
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
              <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 200">
                <template #default="{ row }">
                  <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onJobAction(c, row)">
                    <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                    <template #dropdown>
                      <el-dropdown-menu>
                        <el-dropdown-item v-if="row.status === 'success'" command="open">查看界面</el-dropdown-item>
                        <el-dropdown-item v-if="canRetry(row)" command="retry">重试</el-dropdown-item>
                        <el-dropdown-item v-if="!isDone(row.status)" command="cancel"
                                          :disabled="!canWrite">取消</el-dropdown-item>
                      </el-dropdown-menu>
                    </template>
                  </el-dropdown>
                  <template v-else>
                    <el-button v-if="row.status === 'success'" link type="primary" size="small"
                               @click="openDevicePlugin(row)">查看界面</el-button>
                    <el-button v-if="canRetry(row)" link type="primary" size="small"
                               :disabled="!canWrite" @click="retryJob(row)">重试</el-button>
                    <el-button v-if="!isDone(row.status)" link type="danger" size="small"
                               :disabled="!canWrite" @click="cancelJob(row)">取消</el-button>
                  </template>
                </template>
              </el-table-column>
              <template #empty><el-empty description="还没有部署任务" :image-size="54" /></template>
            </el-table>
            <div v-if="jobRows.length > jobPer" class="list-pager">
              <el-pagination v-model:current-page="jobPage" :page-size="jobPer" :total="jobRows.length"
                             layout="prev, pager, next, total" background />
            </div>
          </el-tab-pane>
        </el-tabs>
      </el-tab-pane>

      <el-tab-pane label="Relay 插件" name="relay">
        <PluginRepoPane
          kind="relay"
          :rows="relayRows"
          :loading="loading"
          :can-write="canWrite"
          :relay-state="relayLocal"
          @detail="goDetail"
          @install-relay="installRelay"
          @download="download"
        />
      </el-tab-pane>

      <el-tab-pane label="Client 插件" name="client">
        <PluginRepoPane
          kind="client"
          :rows="clientRows"
          :loading="loading"
          :can-write="canWrite"
          @detail="goDetail"
          @copy-cmd="copyInstallCmd"
          @download="download"
        />
      </el-tab-pane>
    </el-tabs>

    <!-- 上传：先传 .so 到 plugins/_incoming/<kind>，再入库 -->
    <el-dialog v-model="up.open" title="上传插件" :width="isPhone ? '94%' : '640px'"
               :close-on-click-modal="false">
      <el-form :model="up.form" label-width="96px" class="plg-form">
        <el-form-item label="类型" required>
          <el-select v-model="up.form.kind" class="w160">
            <el-option v-for="k in KINDS" :key="k.value" :label="k.label" :value="k.value" />
          </el-select>
          <span class="muted plg-hint">插件会进入对应类型的仓库；id 在三类间全局唯一</span>
        </el-form-item>
        <el-form-item label="插件 ID" required>
          <el-input v-model="up.form.id" placeholder="sysop-host（小写字母开头，可含 - _）" />
        </el-form-item>
        <el-form-item label="名称">
          <el-input v-model="up.form.label" placeholder="显示名，留空用 ID" />
        </el-form-item>
        <el-form-item label="版本" required>
          <div class="plg-inline">
            <el-input v-model="up.form.version" placeholder="1.0.0" class="w160" />
            <el-select v-model="up.form.arch" class="w140">
              <el-option v-for="a in ARCHS" :key="a" :label="a" :value="a" />
            </el-select>
          </div>
        </el-form-item>
        <el-form-item label="说明">
          <el-input v-model="up.form.description" placeholder="一句话说明，列表里显示" />
        </el-form-item>
        <el-form-item label="变更记录">
          <el-input v-model="up.form.changelog" placeholder="可选" />
        </el-form-item>
        <el-form-item label="说明（Markdown）">
          <el-input v-model="up.form.doc" type="textarea" :rows="8"
                    placeholder="功能说明，支持表格与围栏代码里的 ASCII 图" />
        </el-form-item>
        <el-form-item label="插件文件" required>
          <el-upload :auto-upload="false" :limit="1" accept=".so" :on-change="onFile"
                     :on-remove="() => (up.file = null)">
            <el-button>选择 .so</el-button>
            <template #tip>
              <div class="muted plg-file" v-if="up.file">{{ up.file.name }} · {{ bytes(up.file.size) }}</div>
            </template>
          </el-upload>
        </el-form-item>
        <el-progress v-if="up.pct > 0" :percentage="up.pct" :stroke-width="6" />
      </el-form>
      <template #footer>
        <el-button @click="up.open = false">取消</el-button>
        <el-button type="primary" :loading="up.saving" :disabled="!up.file" @click="submitUpload">上传并入库</el-button>
      </template>
    </el-dialog>

    <DeployDialog ref="deployDlg" @created="onDeployed" />

    <el-dialog v-model="bd.open" title="批量部署" :width="isPhone ? '94%' : '720px'"
               :close-on-click-modal="false">
      <el-form label-width="96px" class="plg-form">
        <el-form-item label="插件">
          <div class="bd-plugins">
            <el-tag v-for="p in sel" :key="p.id" size="small" effect="plain">{{ p.name }}</el-tag>
          </div>
        </el-form-item>
        <el-form-item label="动作">
          <el-select v-model="bd.action" class="w200">
            <el-option v-for="a in BATCH_ACTIONS" :key="a.value" :label="a.label" :value="a.value" />
          </el-select>
          <span class="muted plg-hint">
            {{ bd.action === 'install' ? '使用各插件的最新版本' : '直接下发指令，不传文件' }}
          </span>
        </el-form-item>
        <el-form-item label="设备" required>
          <el-select v-model="bd.devids" multiple filterable collapse-tags collapse-tags-tooltip
                     class="w-full" placeholder="选择目标设备">
            <el-option v-for="d in devices" :key="d.devid"
                       :label="d.devid + (d.online ? '' : '（离线）')" :value="d.devid">
              <span>{{ d.devid }}</span>
              <el-tag size="small" :type="d.online ? 'success' : 'info'" class="plg-dev-tag">
                {{ d.online ? '在线' : '离线' }}
              </el-tag>
            </el-option>
          </el-select>
        </el-form-item>
      </el-form>
      <el-alert type="info" :closable="false" show-icon
                :title="'将把 ' + sel.length + ' 个插件' + (bd.action === 'install' ? '的最新版本' : '') +
                        '部署到 ' + bd.devids.length + ' 台设备' + (bd.action === 'install' ? '，每个插件各建一个批次' : '')" />
      <template #footer>
        <el-button @click="bd.open = false">取消</el-button>
        <el-button type="primary" :loading="bd.saving" :disabled="!bd.devids.length || !sel.length"
                   @click="submitBatch">
          创建作业（{{ sel.length }} 个插件 × {{ bd.devids.length }} 台）
        </el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { bytesIec as bytes, timeShort as fmtTime, copyText } from '@/shared/utils.js'
import { uploadFileChunked } from '@/shared/upload.js'
import { can } from '@/shared/store.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { useVisiblePoll } from '@/shared/useVisiblePoll.js'
import { usePaged } from '@/shared/usePaged.js'
import DeployDialog from '@/components/plugin/DeployDialog.vue'
import PluginRepoPane from '@/components/plugin/PluginRepoPane.vue'
import {
  ACTIONS, BATCH_ACTIONS, actionLabel, isDone, isFailed, jobError, statusLabel, statusType,
} from '@/shared/plugin-actions.js'

const ARCHS = ['x86_64', 'armv7l', 'aarch64', 'all']
const KINDS = [
  { label: 'Agent 插件（设备侧）', value: 'agent' },
  { label: 'Relay 插件（relay 本机）', value: 'relay' },
  { label: 'Client 插件（客户端本机）', value: 'client' },
]
const KIND_NAMES = ['agent', 'relay', 'client']
function normalizeKind(k) {
  const s = String(k || '')
  return KIND_NAMES.includes(s) ? s : 'agent'
}

const route = useRoute()
const router = useRouter()
const { isPhone } = useBreakpoint()
const canWrite = computed(() => can('plugin.write'))

const kindTab = ref(normalizeKind(route.query.tab))
const tab = ref('repo')
const loading = ref(false)
const repo = ref([])
const relayLocal = ref({})

const jobs = ref([])
const jobLoading = ref(false)
const jobBatch = ref('')
const jobState = ref('all')
const JOB_STATES = [
  { label: '全部', value: 'all' },
  { label: '进行中', value: 'active' },
  { label: '失败', value: 'failed' },
]

const devices = ref([])

const up = reactive({
  open: false, saving: false, pct: 0, file: null,
  form: { kind: 'agent', id: '', label: '', version: '', arch: 'x86_64', description: '', changelog: '', doc: '' },
})
const bd = reactive({ open: false, saving: false, action: 'install', devids: [] })
const sel = ref([])
const agentPane = ref(null)
const deployDlg = ref(null)

const agentRows = computed(() => repo.value.filter((p) => normalizeKind(p.kind) === 'agent'))
const relayRows = computed(() => repo.value.filter((p) => p.kind === 'relay'))
const clientRows = computed(() => repo.value.filter((p) => p.kind === 'client'))

const activeJobs = computed(() => jobs.value.filter((j) => !isDone(j.status)).length)
const jobRows = computed(() => {
  if (jobState.value === 'active') return jobs.value.filter((j) => !isDone(j.status))
  if (jobState.value === 'failed') return jobs.value.filter((j) => isFailed(j.status))
  return jobs.value
})
const failedHere = computed(() => jobRows.value.filter((j) => isFailed(j.status)))
const { page: jobPage, per: jobPer, rows: pagedJobRows } = usePaged(jobRows, { per: 20, reset: [jobState] })
function latestVer(row) {
  return (row && row.versions && row.versions[0]) || null
}

function goDetail(row) {
  if (!row) return
  const kind = normalizeKind(row.kind)
  router.push({ path: '/plugins/' + kind + '/' + encodeURIComponent(row.id) })
}

function onKindChange(k) {
  kindTab.value = normalizeKind(k)
  router.replace({ path: '/plugins', query: { ...route.query, tab: kindTab.value } })
}
watch(() => route.query.tab, (t) => {
  const k = normalizeKind(t)
  if (k !== kindTab.value) kindTab.value = k
})

async function loadRepo() {
  loading.value = true
  try {
    const r = await Api.get('/api/v1/plugins')
    repo.value = (r && r.items) || []
  } catch (e) {
    ElMessage.error('读取仓库失败：' + (e.message || e))
  } finally {
    loading.value = false
  }
}

async function loadRelayState() {
  try {
    const r = await Api.get('/api/v1/relay-plugins')
    const m = {}
    for (const it of (r && r.items) || []) m[it.id] = it
    relayLocal.value = m
  } catch (e) {
    relayLocal.value = {}
  }
}

async function loadDevices() {
  try {
    const [ag, dv] = await Promise.all([
      Api.get('/api/v1/agents').catch(() => []),
      Api.get('/api/v1/devices').catch(() => []),
    ])
    const by = new Map()
    for (const d of dv || []) by.set(d.devid, { devid: d.devid, online: false })
    for (const a of ag || []) by.set(a.devid, { devid: a.devid, online: true })
    devices.value = Array.from(by.values()).sort((a, b) => (a.devid < b.devid ? -1 : 1))
  } catch (e) {
    devices.value = []
  }
}

async function loadJobs() {
  jobLoading.value = true
  try {
    const r = await Api.get('/api/v1/plugins/jobs' + (jobBatch.value ? '?batch=' + encodeURIComponent(jobBatch.value) : ''))
    jobs.value = (r && r.items) || []
  } catch (e) {
    // 轮询失败不打扰
  } finally {
    jobLoading.value = false
  }
}

async function reload() {
  await Promise.all([loadRepo(), loadJobs(), loadRelayState()])
}

function openUpload() {
  up.form = {
    kind: kindTab.value, id: '', label: '', version: '', arch: 'x86_64',
    description: '', changelog: '', doc: '',
  }
  up.file = null
  up.pct = 0
  up.open = true
}

function onFile(uploadFile) {
  up.file = uploadFile?.raw || null
  const m = up.file && up.file.name.match(/^lib([a-z0-9_-]+)\.so$/i)
  if (m && !up.form.id) up.form.id = m[1]
}

async function submitUpload() {
  const f = up.form
  if (!f.id || !f.version || !up.file) {
    ElMessage.warning('插件 ID、版本和文件必填')
    return
  }
  up.saving = true
  up.pct = 0
  try {
    const kind = normalizeKind(f.kind)
    const dir = 'plugins/_incoming/' + kind + '/' + Math.random().toString(36).slice(2) + Date.now().toString(36)
    const name = 'lib' + f.id + '.so'
    const base = '/api/v1/plugins/upload/' + encodeURIComponent(name) + '?dir=' + encodeURIComponent(dir)
    await uploadFileChunked({ url: base, sep: '&', file: up.file, onProgress: (p) => { up.pct = p } })
    const r = await Api.post('/api/v1/plugins/commit', {
      kind, id: f.id, version: f.version, arch: f.arch, dir, name,
      label: f.label, description: f.description, changelog: f.changelog, doc: f.doc,
    })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '入库失败')
    ElMessage.success('已入库 ' + f.id + ' ' + f.version)
    up.open = false
    kindTab.value = kind
    await Promise.all([loadRepo(), loadRelayState()])
  } catch (e) {
    ElMessage.error('上传失败：' + (e.message || e))
  } finally {
    up.saving = false
  }
}

function download(row, v) {
  if (!v) return
  const url = v.download || ('/api/v1/plugins/' + normalizeKind(row.kind) + '/' +
    encodeURIComponent(row.id) + '/download?version=' + encodeURIComponent(v.version) +
    '&arch=' + encodeURIComponent(v.arch))
  window.open(url, '_blank')
}

function copyInstallCmd(row, v) {
  if (!row) return
  const ver = (v && v.version) || (latestVer(row)?.version || '')
  const arch = (v && v.arch) || (latestVer(row)?.arch || '')
  const cmd = 'rtunnel-client client-plugin install --id ' + row.id +
    (ver ? ' --version ' + ver : '') + (arch ? ' --arch ' + arch : '') +
    ' --rt ' + location.origin + ' --atk-file <atk 令牌文件>'
  copyText(cmd)
  ElMessage.success('已复制安装命令')
}

async function installRelay(row, v) {
  if (!row) return
  const ver = (v && v.version) || (latestVer(row)?.version || '')
  const arch = (v && v.arch) || (latestVer(row)?.arch || '')
  try {
    await ElMessageBox.confirm('把 ' + row.id + ' ' + ver + ' (' + arch + ') 安装到当前 relay？',
      '安装到本 relay', { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.post('/api/v1/relay-plugins/install', { id: row.id, version: ver, arch })
    ElMessage.success('已安装到本 relay')
    await loadRelayState()
  } catch (e) {
    ElMessage.error('安装失败：' + (e.message || e))
  }
}

function onPaneSelection(rows) {
  sel.value = rows || []
}

function openDeploy(row, v) {
  if (!row || !deployDlg.value) return
  deployDlg.value.openWith({ id: row.id, name: row.name, versions: row.versions || [] },
    v || latestVer(row))
}

function onDeployed(ev) {
  kindTab.value = 'agent'
  tab.value = 'jobs'
  jobBatch.value = (ev && ev.batchId) || ''
  loadJobs()
  startPoll()
}

function openBatch() {
  if (!sel.value.length) return
  bd.action = 'install'
  bd.devids = []
  bd.open = true
  if (!devices.value.length) loadDevices()
}

async function submitBatch() {
  if (!sel.value.length || !bd.devids.length) return
  bd.saving = true
  let batches = 0
  let created = 0
  const failed = []
  try {
    for (const p of sel.value) {
      const v = latestVer(p)
      const r = await Api.post('/api/v1/plugins/deploy', {
        action: bd.action,
        id: p.id,
        version: bd.action === 'install' ? (v ? v.version : '') : '',
        arch: bd.action === 'install' ? (v ? v.arch : '') : '',
        devids: bd.devids,
      })
      if (r && r.ok === true) {
        batches++
        created += (r.data && r.data.created) || 0
      } else {
        failed.push(p.id)
      }
    }
    if (batches) {
      ElMessage.success('已创建 ' + batches + ' 个批次 · ' + created + ' 个作业' +
        (failed.length ? ' · ' + failed.length + ' 个插件提交失败' : ''))
      bd.open = false
      kindTab.value = 'agent'
      tab.value = 'jobs'
      jobBatch.value = ''
      await loadJobs()
      startPoll()
    } else {
      ElMessage.error('提交失败：' + (failed.length ? failed.join('、') : '没有可部署的插件'))
    }
    sel.value = []
    agentPane.value && agentPane.value.clearSelection()
  } catch (e) {
    ElMessage.error('提交失败：' + (e.message || e))
  } finally {
    bd.saving = false
  }
}

function openDevicePlugin(row) {
  if (!row || !row.devid || !row.plugin) return
  router.push({ path: '/agents/' + encodeURIComponent(row.devid),
    query: { tab: 'plugins', plugin: row.plugin } })
}

function batchCount(row) {
  return pagedJobRows.value.filter((j) => j.batch_id === row.batch_id).length
}

function spanBatch({ row, columnIndex, rowIndex }) {
  if (isPhone.value || columnIndex !== 0) return
  const rows = pagedJobRows.value
  if (rowIndex > 0 && rows[rowIndex - 1].batch_id === row.batch_id) {
    return { rowspan: 0, colspan: 0 }
  }
  return { rowspan: batchCount(row), colspan: 1 }
}

function canRetry(row) {
  return isFailed(row.status) && !!row.plugin
}

async function retryJobs(rows) {
  if (!rows.length) return
  const failed = []
  let created = 0
  for (const j of rows) {
    const r = await Api.post('/api/v1/plugins/deploy', {
      action: j.action, id: j.plugin, version: j.version || '', arch: j.arch || '',
      devids: [j.devid],
    })
    if (r && r.ok === true) created += (r.data && r.data.created) || 0
    else failed.push(j.devid)
  }
  if (created) {
    ElMessage.success('已重试 ' + created + ' 台' + (failed.length ? ' · ' + failed.length + ' 台提交失败' : ''))
    await loadJobs()
    startPoll()
  } else {
    ElMessage.error('重试失败：' + (failed.join('、') || '没有可重试的行'))
  }
}

function retryJob(row) { return retryJobs([row]) }
function retryFailed() { return retryJobs(failedHere.value) }

async function cancelJob(row) {
  try {
    await Api.post('/api/v1/plugins/jobs/' + row.id + '/cancel', {})
    ElMessage.success('已取消')
    await loadJobs()
  } catch (e) {
    ElMessage.error('取消失败：' + (e.message || e))
  }
}

const poll = useVisiblePoll(async () => {
  if (kindTab.value !== 'agent' || tab.value !== 'jobs') return
  await loadJobs()
  if (!activeJobs.value) stopPoll()
}, 3000, { autoStart: false, immediate: false })
function startPoll() {
  stopPoll()
  poll.start()
}
function stopPoll() { poll.stop() }

onMounted(async () => {
  await Promise.all([loadRepo(), loadJobs(), loadRelayState()])
  if (activeJobs.value) startPoll()
})
onBeforeUnmount(stopPoll)

defineExpose({ reload })
</script>

<style scoped>
.panel-head { display: flex; align-items: baseline; gap: 8px; flex-wrap: wrap; }
.panel-head h2 { margin: 0; }
.spacer { flex: 1; }
.plg-kind-tabs { margin-top: 6px; }
.plg-tabs { margin-top: 2px; }
.plg-table { width: 100%; }
.mono { font-family: var(--el-font-family-mono, monospace); }
.w200 { width: 200px; }
.w220 { width: 220px; }
.w140 { width: 140px; }
.w160 { width: 160px; }
.w-full { width: 100%; }
.plg-jobs-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; flex-wrap: wrap; }
.batch-n { margin-top: 2px; font-size: 12px; color: var(--el-text-color-secondary); }
.plg-hint { margin-left: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.plg-file { margin-top: 4px; }
.plg-dev-tag { float: right; }
.plg-badge { margin-left: 6px; }
.plg-inline { display: flex; gap: 8px; width: 100%; }
.plg-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 4px; }
.plg-cell-line { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; font-size: 12px; }
.plg-cell-desc { font-size: 12px; color: var(--el-text-color-secondary); }
.plg-cell-err { margin-top: 4px; font-size: 12px; color: var(--el-color-danger); line-height: 1.4; word-break: break-all; }
.bd-plugins { display: flex; flex-wrap: wrap; gap: 6px; }
@media (max-width: 599px) {
  .panel-head { flex-wrap: wrap; row-gap: 8px; }
  .panel-head > .muted { display: none; }
}
</style>

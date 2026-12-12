<template>
  <div class="panel">
    <div class="panel-head">
      <h2>插件</h2>
      <span class="muted">包仓库、版本与批量部署</span>
      <span class="spacer" />
      <el-button v-if="canWrite" type="primary" @click="openUpload">上传插件</el-button>
      <el-button @click="reload">刷新</el-button>
    </div>

    <el-tabs v-model="tab" class="plg-tabs">
      <el-tab-pane label="插件仓库" name="repo">
        <!-- 桌面按列铺开；手机把版本/大小/时间折进「插件」单元格，避免横向滚动后
             操作列看不见（与账号、中继地址等页保持同一套手机端规则）。 -->
        <el-table :data="repo" v-loading="loading" row-key="id" class="plg-table">
          <el-table-column label="插件" :min-width="isPhone ? 0 : 220">
            <template #default="{ row }">
              <div class="plg-name">{{ row.name }}</div>
              <div class="plg-id mono">{{ row.id }}</div>
              <div v-if="isPhone" class="plg-cell-sub">
                <div class="plg-cell-line">
                  <el-tag size="small" effect="plain">{{ curVer(row)?.version || '—' }}</el-tag>
                  <span class="mono">{{ curVer(row)?.arch }}</span>
                  <span>{{ bytes(curVer(row)?.size) }}</span>
                  <span class="muted">{{ fmtTime(curVer(row)?.mtime_ms) }}</span>
                </div>
                <el-select v-model="pick[row.id]" size="small" @change="onPick(row)">
                  <el-option v-for="v in row.versions" :key="v.version + v.arch"
                             :label="v.version + ' · ' + v.arch" :value="v.version + '|' + v.arch" />
                </el-select>
                <div v-if="row.description" class="plg-cell-desc">{{ row.description }}</div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="版本" width="200">
            <template #default="{ row }">
              <el-select v-model="pick[row.id]" size="small" class="w200" @change="onPick(row)">
                <el-option v-for="v in row.versions" :key="v.version + v.arch"
                           :label="v.version + ' · ' + v.arch" :value="v.version + '|' + v.arch" />
              </el-select>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="大小" width="92">
            <template #default="{ row }">{{ bytes(curVer(row)?.size) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="更新时间" width="150">
            <template #default="{ row }">{{ fmtTime(curVer(row)?.mtime_ms) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="description" label="说明" min-width="180"
                           show-overflow-tooltip />
          <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 220">
            <template #default="{ row }">
              <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onRepoAction(c, row)">
                <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                <template #dropdown>
                  <el-dropdown-menu>
                    <el-dropdown-item command="doc" :disabled="!curVer(row)?.doc">文档</el-dropdown-item>
                    <el-dropdown-item command="download">下载</el-dropdown-item>
                    <el-dropdown-item command="deploy" :disabled="!canWrite">部署</el-dropdown-item>
                    <el-dropdown-item command="remove" :disabled="!canWrite" divided>删除</el-dropdown-item>
                  </el-dropdown-menu>
                </template>
              </el-dropdown>
              <template v-else>
                <el-button link type="primary" size="small" :disabled="!curVer(row)?.doc"
                           @click="openDoc(row)">文档</el-button>
                <el-button link type="primary" size="small" @click="download(row)">下载</el-button>
                <el-button link type="primary" size="small" :disabled="!canWrite"
                           @click="openDeploy(row)">部署</el-button>
                <el-button link type="danger" size="small" :disabled="!canWrite"
                           @click="removeVer(row)">删除</el-button>
              </template>
            </template>
          </el-table-column>
          <template #empty>
            <el-empty description="仓库里还没有插件包。上传 .so 后填版本与说明即可。" :image-size="54" />
          </template>
        </el-table>
      </el-tab-pane>

      <el-tab-pane name="jobs">
        <template #label>
          <span>部署任务<el-badge v-if="activeJobs" :value="activeJobs" type="warning" class="plg-badge" /></span>
        </template>
        <div class="plg-jobs-bar">
          <el-input v-model="jobBatch" size="small" placeholder="批次 ID（可选）" clearable class="w220"
                    @keyup.enter="loadJobs" />
          <el-button size="small" @click="loadJobs">查询</el-button>
          <span class="spacer" />
          <span class="muted">{{ jobs.length }} 条 · 进行中 {{ activeJobs }}</span>
        </div>
        <el-table :data="jobs" v-loading="jobLoading" size="small" class="plg-table">
          <el-table-column :label="isPhone ? '设备 / 插件' : '设备'" :min-width="isPhone ? 190 : 150">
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
          <el-table-column v-if="!isPhone" label="动作" width="120">
            <template #default="{ row }">{{ actionLabel(row.action) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="插件" min-width="180">
            <template #default="{ row }">{{ row.plugin }}<span class="muted" v-if="row.version"> · {{ row.version }}</span></template>
          </el-table-column>
          <el-table-column :label="isPhone ? '状态' : '状态'" :width="isPhone ? 96 : 130">
            <template #default="{ row }">
              <el-tag size="small" :type="statusType(row.status)">{{ statusLabel(row.status, row.phase) }}</el-tag>
              <!-- 手机上错误信息没有悬停提示可看，直接折在状态下面 -->
              <div v-if="isPhone && row.error" class="plg-cell-err">{{ row.error }}</div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="error" label="错误" min-width="200" show-overflow-tooltip />
          <el-table-column v-if="!isPhone" label="时间" width="160">
            <template #default="{ row }">{{ fmtTime(row.finished_ms || row.started_ms || row.created_ms) }}</template>
          </el-table-column>
          <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 150">
            <template #default="{ row }">
              <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onJobAction(c, row)">
                <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                <template #dropdown>
                  <el-dropdown-menu>
                    <el-dropdown-item v-if="row.status === 'success'" command="open">查看界面</el-dropdown-item>
                    <el-dropdown-item command="cancel" :disabled="!canWrite || isDone(row.status)">取消</el-dropdown-item>
                  </el-dropdown-menu>
                </template>
              </el-dropdown>
              <template v-else>
                <!-- 装完直接能跳到设备上的插件界面，不用自己去设备页找 -->
                <el-button v-if="row.status === 'success'" link type="primary" size="small"
                           @click="openDevicePlugin(row)">查看界面</el-button>
                <el-button link type="danger" size="small" :disabled="!canWrite || isDone(row.status)"
                           @click="cancelJob(row)">取消</el-button>
              </template>
            </template>
          </el-table-column>
          <template #empty><el-empty description="还没有部署任务" :image-size="54" /></template>
        </el-table>
      </el-tab-pane>
    </el-tabs>

    <!-- 上传：先传 .so 到 plugins/_incoming，再入库 -->
    <el-dialog v-model="up.open" title="上传插件" :width="isPhone ? '94%' : '640px'"
               :close-on-click-modal="false">
      <el-form :model="up.form" label-width="96px" class="plg-form">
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
        <el-form-item label="Markdown">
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

    <!-- 批量部署 -->
    <el-dialog v-model="dp.open" title="批量部署" :width="isPhone ? '94%' : '720px'"
               :close-on-click-modal="false">
      <el-form :model="dp.form" label-width="96px" class="plg-form">
        <el-form-item label="插件">
          <el-select v-model="dp.form.id" filterable class="w260" @change="onDeployPlugin">
            <el-option v-for="p in repo" :key="p.id" :label="p.name + ' · ' + p.id" :value="p.id" />
          </el-select>
        </el-form-item>
        <el-form-item label="版本">
          <el-select v-model="dp.form.ver" class="w220">
            <el-option v-for="v in deployVersions" :key="v.version + v.arch"
                       :label="v.version + ' · ' + v.arch" :value="v.version + '|' + v.arch" />
          </el-select>
        </el-form-item>
        <el-form-item label="动作">
          <el-select v-model="dp.form.action" class="w200">
            <el-option v-for="a in ACTIONS" :key="a.value" :label="a.label" :value="a.value" />
          </el-select>
          <span class="muted plg-hint">{{ actionHint }}</span>
        </el-form-item>
        <el-form-item label="设备" required>
          <el-select v-model="dp.form.devids" multiple filterable collapse-tags collapse-tags-tooltip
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
                title="安装会先把 .so 推到设备的 plugins/stage，再调用设备插件接口；加载/卸载/回滚直接下发。" />
      <template #footer>
        <el-button @click="dp.open = false">取消</el-button>
        <el-button type="primary" :loading="dp.saving" :disabled="!dp.form.devids.length" @click="submitDeploy">
          提交（{{ dp.form.devids.length }} 台）
        </el-button>
      </template>
    </el-dialog>

    <el-drawer v-model="doc.open" :title="'插件文档 · ' + (doc.title || '')"
               :size="isPhone ? '100%' : '700px'">
      <MarkdownView v-if="doc.text" :source="doc.text" />
      <el-empty v-else description="该版本没有说明文档" :image-size="54" />
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { useRouter } from 'vue-router'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import MarkdownView from '@/components/MarkdownView.vue'

const ARCHS = ['x86_64', 'armv7l', 'aarch64', 'all']
const ACTIONS = [
  { value: 'install', label: '安装/更新' },
  { value: 'load', label: '加载' },
  { value: 'enable', label: '设为默认加载' },
  { value: 'unload', label: '停止加载' },
  { value: 'uninstall', label: '卸载（停止加载）' },
  { value: 'reload', label: '重载' },
  { value: 'delete', label: '删除（全部版本）' },
  { value: 'delete_version', label: '删除指定版本' },
  { value: 'rollback', label: '回滚' },
  { value: 'activate', label: '切换到指定版本' },
]
const router = useRouter()
const { isPhone } = useBreakpoint()
const canWrite = computed(() => can('plugin.write'))

const tab = ref('repo')
const loading = ref(false)
const repo = ref([])
const pick = reactive({})

const jobs = ref([])
const jobLoading = ref(false)
const jobBatch = ref('')
const timer = ref(null)

const devices = ref([])

const up = reactive({
  open: false, saving: false, pct: 0, file: null,
  form: { id: '', label: '', version: '', arch: 'x86_64', description: '', changelog: '', doc: '' },
})
const dp = reactive({
  open: false, saving: false,
  form: { id: '', ver: '', action: 'install', devids: [] },
})
const doc = reactive({ open: false, title: '', text: '' })

const activeJobs = computed(() => jobs.value.filter((j) => !isDone(j.status)).length)
const deployVersions = computed(() => {
  const p = repo.value.find((x) => x.id === dp.form.id)
  return (p && p.versions) || []
})
const actionHint = computed(() => {
  const a = ACTIONS.find((x) => x.value === dp.form.action)
  if (!a) return ''
  if (a.value === 'install') return '会推送包并安装到设备'
  if (a.value === 'delete_version' || a.value === 'activate') return '使用上方选择的版本'
  if (a.value === 'rollback') return '回滚到上一版或上方选择的版本'
  return '直接下发指令，不传文件'
})

function bytes(n) {
  if (!n) return '—'
  const u = ['B', 'KiB', 'MiB', 'GiB']
  let v = Number(n)
  let i = 0
  while (v >= 1024 && i < u.length - 1) { v /= 1024; i++ }
  return v.toFixed(i ? 1 : 0) + ' ' + u[i]
}
function fmtTime(ms) {
  if (!ms) return '—'
  const d = new Date(Number(ms))
  const p = (n) => String(n).padStart(2, '0')
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`
}
function isDone(st) { return ['success', 'failed', 'timeout', 'canceled'].includes(st) }
function statusType(st) {
  if (st === 'success') return 'success'
  if (st === 'failed' || st === 'timeout') return 'danger'
  if (st === 'canceled') return 'info'
  return 'warning'
}
function statusLabel(st, phase) {
  if (st === 'running') return phase === 'pushing' ? '推送中' : '执行中'
  const m = { queued: '排队', success: '成功', failed: '失败', timeout: '超时', canceled: '取消' }
  return m[st] || st
}
function actionLabel(a) {
  const m = Object.fromEntries(ACTIONS.map((x) => [x.value, x.label]))
  return m[a] || a
}

function curVer(row) {
  const key = pick[row.id] || (row.versions[0] && row.versions[0].version + '|' + row.versions[0].arch)
  return row.versions.find((v) => v.version + '|' + v.arch === key)
}
function onPick(row) {
  // 选择变化只影响当前行，不需要额外请求
  return curVer(row)
}

async function loadRepo() {
  loading.value = true
  try {
    const r = await Api.get('/api/v1/plugins')
    const items = (r && r.items) || []
    repo.value = items
    for (const p of items) {
      if (!pick[p.id] && p.versions.length) pick[p.id] = p.versions[0].version + '|' + p.versions[0].arch
    }
  } catch (e) {
    ElMessage.error('读取仓库失败：' + (e.message || e))
  } finally {
    loading.value = false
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
  await Promise.all([loadRepo(), loadJobs()])
}

function openUpload() {
  up.form = { id: '', label: '', version: '', arch: 'x86_64', description: '', changelog: '', doc: '' }
  up.file = null
  up.pct = 0
  up.open = true
}

function onFile(uploadFile) {
  up.file = uploadFile?.raw || null
  const m = up.file && up.file.name.match(/^lib([a-z0-9_-]+)\.so$/)
  if (m && !up.form.id) up.form.id = m[1]
}

async function putChunk(url, blob) {
  const r = await fetch(url, {
    method: 'POST',
    body: blob,
    headers: { 'X-Requested-With': 'fetch' },
  })
  if (!r.ok) {
    let msg = 'HTTP ' + r.status
    try {
      const j = await r.json()
      if (j && j.error) msg = j.error
    } catch (e) { /* 非 JSON */ }
    throw new Error(msg)
  }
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
    const dir = 'plugins/_incoming/' + Math.random().toString(36).slice(2) + Date.now().toString(36)
    const name = 'lib' + f.id + '.so'
    const base = '/api/v1/plugins/upload/' + encodeURIComponent(name) + '?dir=' + encodeURIComponent(dir)
    const CHUNK = 8 * 1024 * 1024
    if (up.file.size <= CHUNK) {
      await putChunk(base, up.file)
      up.pct = 100
    } else {
      const uid = Math.random().toString(36).slice(2) + Date.now().toString(36)
      let off = 0
      while (off < up.file.size) {
        const chunk = up.file.slice(off, off + CHUNK)
        await putChunk(`${base}&append=1&upload=${uid}&offset=${off}`, chunk)
        off += chunk.size
        up.pct = Math.round((off / up.file.size) * 100)
      }
      await putChunk(`${base}&finalize=1&upload=${uid}`, new Blob([]))
      up.pct = 100
    }
    const r = await Api.post('/api/v1/plugins/commit', {
      id: f.id, version: f.version, arch: f.arch, dir, name,
      label: f.label, description: f.description, changelog: f.changelog, doc: f.doc,
    })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '入库失败')
    ElMessage.success('已入库 ' + f.id + ' ' + f.version)
    up.open = false
    await loadRepo()
  } catch (e) {
    ElMessage.error('上传失败：' + (e.message || e))
  } finally {
    up.saving = false
  }
}

function openDoc(row) {
  const v = curVer(row)
  if (!v) return
  doc.title = row.name + ' ' + v.version
  doc.text = ''
  doc.open = true
  fetch('/api/v1/plugins/' + encodeURIComponent(row.id) + '/doc?version=' +
    encodeURIComponent(v.version) + '&arch=' + encodeURIComponent(v.arch),
    { headers: { 'X-Requested-With': 'fetch' } })
    .then((r) => (r.ok ? r.text() : ''))
    .then((t) => { doc.text = t || '' })
    .catch(() => { doc.text = '' })
}

// 手机端操作列是下拉菜单：命令名集中映射，避免在模板里写一串三元表达式
function onRepoAction(cmd, row) {
  if (cmd === 'doc') return openDoc(row)
  if (cmd === 'download') return download(row)
  if (cmd === 'deploy') return openDeploy(row)
  if (cmd === 'remove') return removeVer(row)
}

function onJobAction(cmd, row) {
  if (cmd === 'open') return openDevicePlugin(row)
  if (cmd === 'cancel') return cancelJob(row)
}

function download(row) {
  const v = curVer(row)
  if (!v) return
  window.open(v.download, '_blank')
}

async function removeVer(row) {
  const v = curVer(row)
  if (!v) return
  try {
    await ElMessageBox.confirm(`删除 ${row.id} ${v.version} (${v.arch})？仓库里的 .so 会被移除。`, '删除版本',
      { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.del('/api/v1/plugins/' + encodeURIComponent(row.id) +
      '?version=' + encodeURIComponent(v.version) + '&arch=' + encodeURIComponent(v.arch))
    ElMessage.success('已删除')
    delete pick[row.id]
    await loadRepo()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}

function openDeploy(row) {
  dp.form = { id: row.id, ver: '', action: 'install', devids: [] }
  if (row) {
    const v = curVer(row)
    if (v) dp.form.ver = v.version + '|' + v.arch
  } else if (repo.value.length) {
    dp.form.id = repo.value[0].id
  }
  if (!dp.form.ver && deployVersions.value.length) {
    const v = deployVersions.value[0]
    dp.form.ver = v.version + '|' + v.arch
  }
  dp.open = true
  if (!devices.value.length) loadDevices()
}

function onDeployPlugin() {
  const vs = deployVersions.value
  dp.form.ver = vs.length ? vs[0].version + '|' + vs[0].arch : ''
}

async function submitDeploy() {
  const f = dp.form
  if (!f.id || !f.devids.length) return
  const [version, arch] = String(f.ver || '').split('|')
  dp.saving = true
  try {
    const r = await Api.post('/api/v1/plugins/deploy', {
      action: f.action, id: f.id, version: version || '', arch: arch || '', devids: f.devids,
    })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '提交失败')
    const d = r.data || {}
    ElMessage.success(`已创建任务：${d.created || 0} 台${(d.skipped || []).length ? '，跳过 ' + d.skipped.length : ''}`)
    dp.open = false
    jobBatch.value = d.batch_id || ''
    tab.value = 'jobs'
    await loadJobs()
    startPoll()
  } catch (e) {
    ElMessage.error('提交失败：' + (e.message || e))
  } finally {
    dp.saving = false
  }
}

function openDevicePlugin(row) {
  if (!row || !row.devid || !row.plugin) return
  router.push({ path: '/agents/' + encodeURIComponent(row.devid),
    query: { tab: 'plugins', plugin: row.plugin } })
}

async function cancelJob(row) {
  try {
    await Api.post('/api/v1/plugins/jobs/' + row.id + '/cancel', {})
    ElMessage.success('已取消')
    await loadJobs()
  } catch (e) {
    ElMessage.error('取消失败：' + (e.message || e))
  }
}

function startPoll() {
  stopPoll()
  timer.value = setInterval(() => {
    if (tab.value !== 'jobs') return
    loadJobs().then(() => {
      if (!activeJobs.value) stopPoll()
    })
  }, 3000)
}
function stopPoll() {
  if (timer.value) { clearInterval(timer.value); timer.value = null }
}

onMounted(async () => {
  await loadRepo()
  await loadJobs()
  if (activeJobs.value) startPoll()
})
onBeforeUnmount(stopPoll)

defineExpose({ reload })
</script>

<style scoped>
.panel-head { display: flex; align-items: baseline; gap: 8px; }
.panel-head h2 { margin: 0; }
.spacer { flex: 1; }
.plg-tabs { margin-top: 6px; }
.plg-table { width: 100%; }
.plg-name { font-weight: 500; }
.plg-id { font-size: 12px; color: var(--el-text-color-secondary); }
.mono { font-family: var(--el-font-family-mono, monospace); }
.w200 { width: 200px; }
.w220 { width: 220px; }
.w140 { width: 140px; }
.w160 { width: 160px; }
.w260 { width: 260px; }
.w-full { width: 100%; }
.plg-jobs-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; }
.plg-hint { margin-left: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.plg-file { margin-top: 4px; }
.plg-dev-tag { float: right; }
.plg-badge { margin-left: 6px; }
.plg-inline { display: flex; gap: 8px; width: 100%; }
.plg-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 4px; }
.plg-cell-line { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; font-size: 12px; }
.plg-cell-desc { font-size: 12px; color: var(--el-text-color-secondary); }
.plg-cell-err { margin-top: 4px; font-size: 12px; color: var(--el-color-danger); line-height: 1.4; word-break: break-all; }
@media (max-width: 599px) {
  /* 标题 + 说明 + 两个按钮在 390px 下一行放不下：说明隐藏，按钮换到第二行 */
  .panel-head { flex-wrap: wrap; row-gap: 8px; }
  .panel-head > .muted { display: none; }
  .plg-jobs-bar { flex-wrap: wrap; row-gap: 8px; }
  .plg-jobs-bar .spacer { display: none; }
  .w160, .w140 { width: 100%; }
  .plg-form :deep(.el-form-item__label) { width: 78px !important; }
  .plg-form :deep(.el-form-item__content) { min-width: 0; }
}
</style>

<template>
  <PluginIdePane v-if="view === 'develop' && sub === 'ide'" />
  <div v-else class="panel plg-page">
    <div class="panel-head plg-head">
      <h2>插件中心</h2>
      <span class="muted plg-lead">发现、发布与运营插件</span>
      <span class="spacer" />
      <el-button @click="router.push('/relay-plugins')">Relay 本机插件</el-button>
      <el-button v-if="canWrite" type="primary" @click="openUpload">上传插件</el-button>
      <el-button @click="reloadAll">刷新</el-button>
    </div>

    <el-alert v-if="permNotice" type="warning" :closable="true" show-icon class="plg-notice"
              :title="permNotice" @close="permNotice = ''" />

    <el-tabs v-model="view" class="plg-views" @tab-change="onViewChange">
      <el-tab-pane label="插件市场" name="market" />
      <el-tab-pane label="发布与部署" name="publish" />
      <el-tab-pane v-if="canModerate" label="平台运营" name="ops" />
      <el-tab-pane label="开发" name="develop" />
    </el-tabs>

    <!-- 插件市场：发现 / 全部插件 + 宿主筛选 -->
    <template v-if="view === 'market'">
      <div class="plg-browse-head">
        <el-tabs v-model="sub" class="plg-tabs" @tab-change="onSubChange">
          <el-tab-pane label="发现" name="discover" />
          <el-tab-pane label="全部插件" name="repo" />
        </el-tabs>
        <div class="plg-kind-filter">
          <el-segmented v-model="kindTab" :options="KIND_OPTIONS" class="plg-kind-seg" @change="onKindChange" />
        </div>
      </div>

      <div v-if="sub === 'discover'" class="plg-sub-body">
        <PluginDiscoverPane :kind="kindTab" :revisions="revisions" @detail="goDetail" />
      </div>

      <div v-else-if="sub === 'repo'" class="plg-sub-body">
        <PluginRepoPane
          :key="kindTab"
          ref="repoPane"
          :kind="kindTab"
          :can-write="canWrite"
          :selectable="kindTab === 'agent'"
          :relay-state="relayLocal"
          :relay-loading="relayLoading"
          :relay-error="relayError"
          :revisions="revisions"
          @detail="goDetail"
          @deploy="openDeploy"
          @install-relay="installRelay"
          @download="download"
          @copy-cmd="copyInstallCmd"
          @batch="openBatch"
          @selection-change="onPaneSelection"
        />
      </div>
    </template>

    <!-- 发布与部署：审核/我的发布、部署任务、开发者 -->
    <template v-else-if="view === 'publish'">
      <el-tabs v-model="sub" class="plg-tabs plg-section-tabs" @tab-change="onSubChange">
        <el-tab-pane v-if="canReview || canPublish" :label="canReview ? '审核队列' : '我的发布'" name="review" />
        <el-tab-pane name="jobs">
          <template #label>
            <span>部署任务<el-badge v-if="activeJobs" :value="activeJobs" type="warning" class="plg-badge" /></span>
          </template>
        </el-tab-pane>
        <el-tab-pane label="开发者" name="developers" />
      </el-tabs>

      <div v-if="sub === 'review'" class="plg-sub-body">
        <PluginReviewQueue
          :key="canReview ? 'rev-all' : 'mine-all'"
          default-state="pending"
          kind=""
          :revisions="revisions"
          @detail="goDetail"
          @changed="onReviewChanged"
        />
      </div>
      <div v-else-if="sub === 'jobs'" class="plg-sub-body">
        <div class="plg-sub-intro">
          <span>Agent 插件部署任务</span>
          <span class="muted">查看安装、卸载与版本切换的执行结果；重试与取消需要 plugin.write 权限</span>
        </div>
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
        <div class="list-pager">
          <el-pagination v-model:current-page="jobPage" :page-size="jobPer" :total="jobRows.length"
                         layout="prev, pager, next, total" background />
        </div>
      </div>
      <div v-else-if="sub === 'developers'" class="plg-sub-body">
        <PluginDevelopersPane @detail="goDetail" />
      </div>
    </template>

    <!-- 平台运营：推荐位、榜单与审核、插件类型、功能分类、标签与别名 -->
    <template v-else-if="view === 'ops' && canModerate">
      <el-tabs v-model="sub" class="plg-tabs" @tab-change="onSubChange">
        <el-tab-pane label="推荐位" name="slots" />
        <el-tab-pane label="榜单与审核" name="ranking" />
        <el-tab-pane label="插件类型" name="types" />
        <el-tab-pane label="功能分类" name="categories" />
        <el-tab-pane label="标签与别名" name="tags" />
      </el-tabs>
      <div v-if="sub === 'slots' || sub === 'ranking'" class="plg-sub-body">
        <PluginRecommendPane :section="sub" @detail="goDetail" />
      </div>
      <div v-else-if="sub === 'types' || sub === 'categories' || sub === 'tags'" class="plg-sub-body">
        <PluginTaxonomyPane :section="sub" />
      </div>
    </template>

    <!-- 开发资料保留在插件中心；IDE 以完整工作台呈现 -->
    <template v-else-if="view === 'develop'">
      <div class="plg-browse-head">
        <el-tabs v-model="sub" class="plg-tabs" @tab-change="onSubChange">
          <el-tab-pane label="开发指南" name="guide" />
          <el-tab-pane label="开发文档" name="dev" />
        </el-tabs>
        <el-button v-if="canRead" type="primary" @click="onSubChange('ide')">打开插件 IDE</el-button>
      </div>
      <div class="plg-doc">
        <PluginDocPane :kind="sub" />
      </div>
    </template>

    <!-- 上传：先传 .so 到 plugins/_incoming/<kind>，再带完整 v2 meta 入库 -->
    <el-dialog v-model="up.open" title="上传插件" :width="isPhone ? '94%' : '720px'"
               :close-on-click-modal="false" class="plg-upload-dlg">
      <el-alert v-if="uploadPendingHint" type="info" :closable="false" show-icon class="plg-upload-hint"
                title="新版本入库后进入待审核，审核通过后才会公开；具备 plugin.write 权限可直接发布" />
      <div class="plg-upload-intro muted">上传插件二进制并补齐发布元数据；带 * 为入库必填项。</div>
      <el-form ref="upFormRef" :model="up.form" :rules="upRules" label-position="top" class="plg-form plg-upload-form">
        <div class="up-sec-title">发布信息</div>
        <el-form-item label="类型" prop="kind">
          <el-select v-model="up.form.kind" class="w-full">
            <el-option v-for="k in KINDS" :key="k.value" :label="k.label" :value="k.value" />
          </el-select>
          <span class="muted plg-hint">进入对应类型仓库；id 在三类间全局唯一</span>
        </el-form-item>
        <el-form-item label="插件 ID" prop="id">
          <el-input v-model="up.form.id" placeholder="sysop-host（小写字母开头，可含 - _）" />
        </el-form-item>
        <el-form-item label="名称" prop="label">
          <el-input v-model="up.form.label" placeholder="显示名，留空用 ID" />
        </el-form-item>
        <el-form-item label="版本" required>
          <div class="plg-inline up-version">
            <el-input v-model="up.form.version" placeholder="1.0.0（SemVer）" />
            <el-select v-model="up.form.arch">
              <el-option v-for="a in ARCHS" :key="a" :label="a" :value="a" />
            </el-select>
          </div>
        </el-form-item>
        <el-form-item label="发布者" prop="publisher">
          <el-input v-model="up.form.publisher" placeholder="开发者 devkey（留空自动推断当前账号所属开发者）" />
        </el-form-item>
        <el-form-item label="类型/分类" required>
          <div class="plg-inline up-tax">
            <el-select v-model="up.form.type" placeholder="插件类型" @change="onUpType">
              <el-option v-for="t in enabledTypes()" :key="t.key" :label="t.name + ' (' + t.key + ')'" :value="t.key" />
            </el-select>
            <el-select v-model="up.form.category" placeholder="功能分类">
              <el-option v-for="c in upCats" :key="c.key" :label="c.name + ' (' + c.key + ')'" :value="c.key" />
            </el-select>
          </div>
        </el-form-item>
        <el-form-item label="标签">
          <el-select v-model="up.form.tags" multiple filterable allow-create default-first-option
                     :multiple-limit="8" placeholder="最多 8 个，输入后回车（2-20 字符）" class="w-full">
            <el-option v-for="t in tagOptions" :key="t" :label="t" :value="t" />
          </el-select>
        </el-form-item>
        <el-form-item label="关键词">
          <el-select v-model="up.form.keywords" multiple filterable allow-create default-first-option
                     :multiple-limit="16" placeholder="最多 16 个，搜索用，输入后回车" class="w-full">
            <el-option v-for="t in tagOptions" :key="'k-' + t" :label="t" :value="t" />
          </el-select>
        </el-form-item>
        <el-form-item label="许可证" prop="license">
          <el-input v-model="up.form.license" placeholder="BSD-3-Clause" />
        </el-form-item>
        <el-form-item label="主页" prop="homepage">
          <el-input v-model="up.form.homepage" placeholder="https://...（可选）" />
        </el-form-item>
        <el-form-item label="说明" prop="description" class="up-full">
          <el-input v-model="up.form.description" placeholder="一句话说明，列表里显示" />
        </el-form-item>
        <div class="up-sec-title">二进制与文档</div>
        <el-form-item label="插件文件" required class="up-full">
          <el-upload :auto-upload="false" :limit="1" accept=".so" :on-change="onFile"
                     :on-remove="() => (up.file = null)">
            <el-button>选择 .so</el-button>
            <template #tip>
              <div class="muted plg-file" v-if="up.file">{{ up.file.name }} · {{ bytes(up.file.size) }}</div>
            </template>
          </el-upload>
        </el-form-item>
        <el-form-item label="变更记录" prop="changelog" class="up-full">
          <el-input v-model="up.form.changelog" placeholder="本版本改了什么（新版本必填）" />
        </el-form-item>
        <el-form-item label="说明（Markdown）" prop="doc" class="up-full">
          <el-input v-model="up.form.doc" type="textarea" :rows="8"
                    placeholder="# 插件名，至少两个 ## 分节（功能 / 操作 / 权限）；支持表格与围栏代码" />
        </el-form-item>
        <el-progress v-if="up.pct > 0" :percentage="up.pct" :stroke-width="6" class="up-full" />
      </el-form>
      <template #footer>
        <el-button @click="up.open = false">取消</el-button>
        <el-button type="primary" :loading="up.saving" @click="submitUpload">上传并入库</el-button>
      </template>
    </el-dialog>

    <DeployDialog ref="deployDlg" @created="onDeployed" />

    <el-dialog v-model="bd.open" title="批量部署" :width="isPhone ? '94%' : '680px'"
               :close-on-click-modal="false" class="plg-batch-dlg">
      <div class="bd-plugins">
        <span class="bd-label">已选插件（{{ sel.length }}）</span>
        <el-tag v-for="p in sel" :key="p.id" size="small" effect="plain">{{ p.name }}</el-tag>
      </div>
      <el-form label-position="top" class="plg-form plg-batch-form">
        <el-form-item label="动作" required>
          <el-select v-model="bd.action" class="w-full">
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
import { enabledCategories, enabledTypes, loadTaxonomy, taxonomy } from '@/shared/plugin-taxonomy.js'
import DeployDialog from '@/components/plugin/DeployDialog.vue'
import PluginRepoPane from '@/components/plugin/PluginRepoPane.vue'
import PluginDiscoverPane from '@/components/plugin/PluginDiscoverPane.vue'
import PluginReviewQueue from '@/components/plugin/PluginReviewQueue.vue'
import PluginDevelopersPane from '@/components/plugin/PluginDevelopersPane.vue'
import PluginRecommendPane from '@/components/plugin/PluginRecommendPane.vue'
import PluginTaxonomyPane from '@/components/plugin/PluginTaxonomyPane.vue'
import PluginDocPane from '@/components/plugin/PluginDocPane.vue'
import PluginIdePane from '@/components/plugin/PluginIdePane.vue'
import {
  BATCH_ACTIONS, actionLabel, isDone, isFailed, jobError, statusLabel, statusType,
} from '@/shared/plugin-actions.js'

const ARCHS = ['x86_64', 'armv7l', 'aarch64', 'all']
const KINDS = [
  { label: 'Agent 插件（设备侧）', value: 'agent' },
  { label: 'Relay 插件（relay 本机）', value: 'relay' },
  { label: 'Client 插件（客户端本机）', value: 'client' },
]
const KIND_NAMES = ['agent', 'relay', 'client']
const KIND_OPTIONS = [
  { label: 'Agent 插件', value: 'agent' },
  { label: 'Relay 插件', value: 'relay' },
  { label: 'Client 插件', value: 'client' },
]
const SECTION_NAMES = ['market', 'publish', 'ops', 'develop']
function normalizeKind(k) {
  const s = String(k || '')
  return KIND_NAMES.includes(s) ? s : 'agent'
}

const route = useRoute()
const router = useRouter()
const { isPhone } = useBreakpoint()
const canWrite = computed(() => can('plugin.write'))
const canRead = computed(() => can('plugin.read'))
const canReview = computed(() => can('plugin.review') || can('plugin.write'))
const canModerate = computed(() => can('plugin.moderate') || can('plugin.write'))
const canPublish = computed(() => can('plugin.publish'))

const view = ref('market')
const kindTab = ref('agent')
const sub = ref('discover')
const permNotice = ref('')
const revisions = ref(0)

const relayLocal = ref({})
const relayLoading = ref(true)
const relayError = ref('')
const repoPane = ref(null)
const deployDlg = ref(null)
const sel = ref([])
const devices = ref([])

// ---- 路由与权限守卫 ----
function replaceQuery(patch) {
  router.replace({ path: '/plugins', query: { ...route.query, ...patch } })
}
function defaultSubFor(name) {
  if (name === 'publish') return (canReview.value || canPublish.value) ? 'review' : 'developers'
  if (name === 'ops') return 'slots'
  if (name === 'develop') return 'guide'
  return 'discover'
}
function sectionQuery(name) {
  const q = { view: name, sub: defaultSubFor(name) }
  if (name === 'market') q.tab = kindTab.value
  return q
}
function applyRoute() {
  const rawView = String(route.query.view || 'market')
  const rawSub = String(route.query.sub || '')
  const wantKind = normalizeKind(route.query.tab)
  const patch = {}
  let v = rawView
  let s = rawSub
  let strictReview = false
  // 旧链接兼容：view=developers/review/recommendations/taxonomy/guide/dev/ide 与 market 下的子页签
  const OPS_SUBS = ['slots', 'ranking', 'types', 'categories', 'tags']
  if (v === 'developers') { v = 'publish'; s = 'developers' }
  else if (v === 'review') { v = 'publish'; s = 'review'; strictReview = true }
  else if (v === 'recommendations') { v = 'ops'; s = 'slots' }
  else if (v === 'taxonomy') { v = 'ops'; s = 'types' }
  else if (v === 'guide' || v === 'dev' || v === 'ide') { s = v; v = 'develop' }
  else if (v === 'market' && (
    ['jobs', 'review', 'developers'].includes(s) ||
    ['recommendations', 'taxonomy', ...OPS_SUBS].includes(s) ||
    ['guide', 'dev', 'ide'].includes(s)
  )) {
    const keepSub = s
    if (['developers', 'jobs', 'review'].includes(keepSub)) { v = 'publish'; s = keepSub }
    else if (['recommendations', 'taxonomy', ...OPS_SUBS].includes(keepSub)) {
      v = 'ops'
      s = keepSub === 'recommendations' ? 'slots' : keepSub === 'taxonomy' ? 'types' : keepSub
    } else { v = 'develop' }
  }
  if (!SECTION_NAMES.includes(v)) { v = 'market'; s = 'discover' }
  if (v !== rawView || s !== rawSub) { patch.view = v; patch.sub = s }

  if (v === 'publish') {
    if (s === 'review') {
      const ok = strictReview ? canReview.value : (canReview.value || canPublish.value)
      if (!ok) {
        permNotice.value = '需要 plugin.review 权限才能访问审核视图，已返回插件市场'
        v = 'market'; s = 'discover'
        patch.view = v; patch.sub = s
      }
    } else if (!['review', 'jobs', 'developers'].includes(s)) {
      s = defaultSubFor(v); patch.sub = s
    }
  } else if (v === 'market') {
    if (!['discover', 'repo'].includes(s)) { s = 'discover'; patch.sub = s }
  } else if (v === 'ops') {
    if (!canModerate.value) {
      permNotice.value = '需要 plugin.moderate 权限才能访问平台运营，已返回插件市场'
      v = 'market'; s = 'discover'
      patch.view = v; patch.sub = s
    } else if (!OPS_SUBS.includes(s)) {
      s = defaultSubFor(v); patch.sub = s
    }
  } else if (v === 'develop') {
    if (s === 'ide' && !canRead.value) {
      permNotice.value = '需要 plugin.read 权限才能访问插件 IDE，已返回插件市场'
      v = 'market'; s = 'discover'
      patch.view = v; patch.sub = s
    } else if (!['guide', 'dev', 'ide'].includes(s)) {
      s = defaultSubFor(v); patch.sub = s
    }
  }
  if (Object.keys(patch).length) replaceQuery(patch)
  view.value = v
  kindTab.value = wantKind
  sub.value = s
  if (v === 'publish' && s === 'jobs') {
    loadJobs()
    if (activeJobs.value) startPoll()
  } else {
    stopPoll()
  }
  if (v === 'market' && wantKind === 'relay') loadRelayState()
}
function onViewChange(name) {
  sel.value = []
  router.replace({ path: '/plugins', query: sectionQuery(name) })
}
function onKindChange(k) {
  const nk = normalizeKind(k)
  router.replace({ path: '/plugins', query: { view: 'market', tab: nk, sub: sub.value || 'discover' } })
  if (nk === 'relay') loadRelayState()
}
function onSubChange(s) {
  sel.value = []
  if (view.value === 'market') {
    router.replace({ path: '/plugins', query: { view: 'market', tab: kindTab.value, sub: s } })
  } else {
    router.replace({ path: '/plugins', query: { view: view.value, sub: s } })
  }
}

watch(() => [route.query.view, route.query.tab, route.query.sub], () => {
  if (route.path === '/plugins') applyRoute()
})

// ---- 列表/详情动作 ----
function goDetail(row) {
  if (!row) return
  const kind = normalizeKind(row.kind || kindTab.value)
  const id = row.id || row.plugin_id || ''
  if (!id) return
  router.push({ path: '/plugins/' + kind + '/' + encodeURIComponent(id) })
}
function onReviewChanged() {
  revisions.value++
}

let relaySeq = 0
async function loadRelayState() {
  const seq = ++relaySeq
  relayLoading.value = true
  relayError.value = ''
  try {
    const r = await Api.get('/api/v1/relay-plugins')
    if (seq !== relaySeq) return
    if (!Array.isArray(r?.items)) throw new Error('宿主未返回插件列表')
    relayLocal.value = Object.fromEntries(r.items.map((it) => [it.id, it]))
  } catch (e) {
    if (seq === relaySeq) relayError.value = e.message
  } finally {
    if (seq === relaySeq) relayLoading.value = false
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

// ---- 上传 ----
const up = reactive({
  open: false, saving: false, pct: 0, file: null,
  form: {
    kind: 'agent', id: '', label: '', version: '', arch: 'x86_64', publisher: '',
    type: '', category: '', tags: [], keywords: [], license: 'BSD-3-Clause', homepage: '',
    description: '', changelog: '', doc: '',
  },
})
const upFormRef = ref(null)
const uploadPendingHint = computed(() => !canWrite.value)
const upCats = computed(() => enabledCategories(up.form.type))
const tagOptions = computed(() => (taxonomy.tags || []).map((t) => t.tag))
const upRules = {
  kind: [{ required: true, message: '请选择插件类型', trigger: 'change' }],
  id: [
    { required: true, message: '插件 ID 必填', trigger: 'blur' },
    { pattern: /^[a-z][a-z0-9_-]{1,39}$/, message: '小写字母开头，可含数字、- 和 _', trigger: 'blur' },
  ],
  version: [
    { required: true, message: '版本必填', trigger: 'blur' },
    { pattern: /^\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?(\+[0-9A-Za-z.-]+)?$/, message: 'SemVer 格式，如 1.0.0', trigger: 'blur' },
  ],
  publisher: [
    { pattern: /^[a-z][a-z0-9-]{1,23}$/, message: 'devkey 2-24 位小写字母/数字/-', trigger: 'blur' },
  ],
  description: [{ required: true, message: '说明必填', trigger: 'blur' }],
  changelog: [{ required: true, message: '新版本必须填写变更记录', trigger: 'blur' }],
  license: [{ required: true, message: '许可证必填', trigger: 'blur' }],
  doc: [{ required: true, message: '请填写 README 说明', trigger: 'blur' }],
  homepage: [{
    validator: (rule, value, cb) => (!value || /^https?:\/\/.+/i.test(String(value).trim()))
      ? cb() : cb(new Error('只允许 http:// 或 https:// 链接')),
    trigger: 'blur',
  }],
  type: [{ required: true, message: '请选择插件类型', trigger: 'change' }],
  category: [{ required: true, message: '请选择功能分类', trigger: 'change' }],
}
function onUpType() {
  const cat = taxonomy.categories.find((c) => c.key === up.form.category)
  if (cat && cat.type_key !== up.form.type) up.form.category = ''
}
function openUpload() {
  up.form = {
    kind: kindTab.value, id: '', label: '', version: '', arch: 'x86_64', publisher: '',
    type: '', category: '', tags: [], keywords: [], license: 'BSD-3-Clause', homepage: '',
    description: '', changelog: '', doc: '',
  }
  up.file = null
  up.pct = 0
  up.open = true
  loadTaxonomy()
  if (upFormRef.value) upFormRef.value.clearValidate()
}
function onFile(uploadFile) {
  up.file = uploadFile?.raw || null
  const m = up.file && up.file.name.match(/^lib([a-z0-9_-]+)\.so$/i)
  if (m && !up.form.id) up.form.id = m[1]
}
async function submitUpload() {
  if (upFormRef.value) {
    try {
      await upFormRef.value.validate()
    } catch (e) {
      return
    }
  }
  if (!up.file) {
    ElMessage.warning('请选择插件文件（lib<id>.so）')
    return
  }
  up.saving = true
  up.pct = 0
  try {
    const f = up.form
    const kind = normalizeKind(f.kind)
    const id = f.id.trim()
    const version = f.version.trim()
    const dir = 'plugins/_incoming/' + kind + '/' + Math.random().toString(36).slice(2) + Date.now().toString(36)
    const name = 'lib' + id + '.so'
    const base = '/api/v1/plugins/upload/' + encodeURIComponent(name) + '?dir=' + encodeURIComponent(dir)
    await uploadFileChunked({ url: base, sep: '&', file: up.file, onProgress: (p) => { up.pct = p } })
    const meta = {
      schema: 2, id, kind, name: f.label.trim() || id, version, arch: f.arch,
      description: f.description.trim(), changelog: f.changelog.trim(),
      type: f.type, category: f.category, tags: f.tags, keywords: f.keywords,
      license: f.license.trim(),
    }
    if (f.publisher.trim()) meta.publisher = f.publisher.trim()
    if (f.homepage.trim()) meta.homepage = f.homepage.trim()
    const r = await Api.post('/api/v1/plugins/commit', {
      kind, id, version, arch: f.arch, dir, name, doc: f.doc, meta,
    })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '入库失败')
    const state = r.state || (r.data && r.data.state) || 'published'
    ElMessage.success('已入库 ' + id + ' ' + version +
      (state === 'pending' ? '，待审核通过后公开' : ''))
    up.open = false
    revisions.value++
    const q = state === 'pending' ? { view: 'publish', sub: 'review' } : { view: 'market', tab: kind, sub: 'repo' }
    router.replace({ path: '/plugins', query: q })
    if (kind === 'relay') loadRelayState()
  } catch (e) {
    ElMessage.error('上传失败：' + (e.message || e))
  } finally {
    up.saving = false
  }
}

// ---- 部署/安装/下载 ----
function download(row, v) {
  if (!v) return
  const kind = normalizeKind(row.kind || kindTab.value)
  const id = row.id || row.plugin_id || ''
  const url = v.download || ('/api/v1/plugins/' + kind + '/' + encodeURIComponent(id) +
    '/download?version=' + encodeURIComponent(v.version) +
    '&arch=' + encodeURIComponent(v.arch))
  window.open(url, '_blank')
}
function copyInstallCmd(row, v) {
  if (!row) return
  const ver = (v && v.version) || (row.latest_version || '')
  const arch = (v && v.arch) || ''
  const cmd = 'rtunnel-client client-plugin install --id ' + row.id +
    (ver ? ' --version ' + ver : '') + (arch ? ' --arch ' + arch : '') +
    ' --rt ' + location.origin + ' --atk-file <atk 令牌文件>'
  copyText(cmd)
  ElMessage.success('已复制安装命令')
}
function latestVer(row) {
  return (row && row.versions && row.versions[0]) || null
}
async function installRelay(row, v) {
  if (!row) return
  const ver = (v && v.version) || row.latest_version || ''
  const arch = (v && v.arch) || ''
  try {
    await ElMessageBox.confirm('把 ' + row.id + ' ' + ver + (arch ? ' (' + arch + ')' : '') +
      ' 安装到当前 relay？', '安装到本 relay', { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    const r = await Api.post('/api/v1/relay-plugins/install', { id: row.id, version: ver, arch })
    if (r?.ok !== true) throw new Error(r?.error || '宿主未确认安装成功')
    ElMessage.success('已安装到本 relay')
  } catch (e) {
    ElMessage.error('安装失败：' + (e.message || e))
  } finally {
    await loadRelayState()
    revisions.value++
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
  router.replace({ path: '/plugins', query: { view: 'publish', sub: 'jobs' } })
  if (ev && ev.batchId) jobBatch.value = ev.batchId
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
const bd = reactive({ open: false, saving: false, action: 'install', devids: [] })
async function submitBatch() {
  if (!sel.value.length || !bd.devids.length) return
  bd.saving = true
  let batches = 0
  let created = 0
  const failed = []
  try {
    for (const p of sel.value) {
      const r = await Api.post('/api/v1/plugins/deploy', {
        action: bd.action,
        id: p.id,
        version: bd.action === 'install' ? (p.versions && p.versions.length ? p.versions[0].version : p.latest_version) : '',
        arch: bd.action === 'install' ? (p.versions && p.versions.length ? p.versions[0].arch : '') : '',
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
      jobBatch.value = ''
      router.replace({ path: '/plugins', query: { view: 'publish', sub: 'jobs' } })
      await loadJobs()
      startPoll()
    } else {
      ElMessage.error('提交失败：' + (failed.length ? failed.join('、') : '没有可部署的插件'))
    }
    sel.value = []
    if (repoPane.value) repoPane.value.clearSelection()
  } catch (e) {
    ElMessage.error('提交失败：' + (e.message || e))
  } finally {
    bd.saving = false
  }
}

// ---- 部署任务 ----
const jobs = ref([])
const jobLoading = ref(false)
const jobBatch = ref('')
const jobState = ref('all')
const JOB_STATES = [
  { label: '全部', value: 'all' },
  { label: '进行中', value: 'active' },
  { label: '失败', value: 'failed' },
]
const activeJobs = computed(() => jobs.value.filter((j) => !isDone(j.status)).length)
const jobRows = computed(() => {
  if (jobState.value === 'active') return jobs.value.filter((j) => !isDone(j.status))
  if (jobState.value === 'failed') return jobs.value.filter((j) => isFailed(j.status))
  return jobs.value
})
const failedHere = computed(() => jobRows.value.filter((j) => isFailed(j.status)))
const { page: jobPage, per: jobPer, rows: pagedJobRows } = usePaged(jobRows, { per: 20, reset: [jobState] })

async function loadJobs() {
  jobLoading.value = true
  try {
    const r = await Api.get('/api/v1/plugins/jobs' +
      (jobBatch.value ? '?batch=' + encodeURIComponent(jobBatch.value) : ''))
    jobs.value = (r && r.items) || []
  } catch (e) {
    // 轮询失败不打扰
  } finally {
    jobLoading.value = false
  }
}
function openDevicePlugin(row) {
  if (!row || !row.devid || !row.plugin) return
  router.push({ path: '/agents/' + encodeURIComponent(row.devid),
    query: { tab: 'plugins', plugin: row.plugin } })
}
function onJobAction(cmd, row) {
  if (cmd === 'open') return openDevicePlugin(row)
  if (cmd === 'retry') return retryJob(row)
  if (cmd === 'cancel') return cancelJob(row)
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
  if (!(view.value === 'publish' && sub.value === 'jobs')) return
  await loadJobs()
  if (!activeJobs.value) stopPoll()
}, 3000, { autoStart: false, immediate: false })
function startPoll() {
  stopPoll()
  poll.start()
}
function stopPoll() { poll.stop() }

async function reloadAll() {
  revisions.value++
  await Promise.all([loadJobs(), loadRelayState()])
}

onMounted(async () => {
  applyRoute()
  loadTaxonomy()
  await Promise.all([loadJobs(), loadRelayState()])
  if (activeJobs.value && view.value === 'publish' && sub.value === 'jobs') startPoll()
})
onBeforeUnmount(stopPoll)

watch(() => kindTab.value, (k) => {
  if (k === 'relay') loadRelayState()
})

defineExpose({ reload: reloadAll })
</script>

<style scoped>
.plg-page { min-width: 0; }
.plg-head { align-items: center; gap: 10px; margin-bottom: 10px; }
.plg-head h2 { margin: 0; font-size: 17px; }
.plg-lead { font-size: 12.5px; }
.spacer { flex: 1; }
.plg-notice { margin: 6px 0 10px; }
.plg-views { margin-top: 2px; }
.plg-views :deep(.el-tabs__header) { margin-bottom: 8px; }
.plg-tabs { margin-top: 2px; }
.plg-section-tabs :deep(.el-tabs__header) { margin-bottom: 12px; }
.bd-plugins {
  display: flex;
  align-items: center;
  gap: 6px;
  flex-wrap: wrap;
  padding: 10px 12px;
  margin-bottom: 14px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
}
.bd-label { font-size: 12px; color: var(--el-text-color-secondary); margin-right: 2px; }
.plg-batch-form :deep(.el-form-item) { margin-bottom: 14px; }
.plg-batch-form :deep(.el-select) { width: 100%; }
.plg-batch-form .plg-hint { display: block; margin-top: 3px; font-size: 12px; line-height: 1.45; }
.plg-browse-head { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; padding: 2px 0 8px; border-bottom: 1px solid var(--el-border-color-lighter); }
.plg-browse-head .plg-tabs { flex: 1 1 240px; min-width: 0; }
.plg-browse-head .plg-tabs :deep(.el-tabs__header) { margin: 0; }
.plg-browse-head .plg-tabs :deep(.el-tabs__nav-wrap::after) { display: none; }
.plg-kind-filter { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.plg-kind-label { font-size: 12px; color: var(--el-text-color-secondary); }
.plg-kind-seg { max-width: 100%; }
.plg-sub-body { padding-top: 14px; min-width: 0; }
.plg-doc { min-width: 0; padding-top: 4px; }
.plg-sub-intro { display: flex; align-items: baseline; gap: 8px; flex-wrap: wrap; margin: 0 0 8px; font-size: 13px; font-weight: 600; }
.plg-sub-intro .muted { font-weight: 400; }
.plg-sub-head { display: flex; align-items: flex-start; justify-content: space-between; gap: 8px; flex-wrap: wrap; margin: 4px 0 10px; }
.plg-sec-title { font-weight: 600; margin-bottom: 2px; }
.plg-table { width: 100%; }
.plg-upload-hint { margin-bottom: 10px; }
.plg-upload-intro { margin: 4px 0 14px; line-height: 1.5; }
.plg-upload-form { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); column-gap: 18px; }
.plg-upload-form :deep(.el-form-item) { margin-bottom: 14px; }
.plg-upload-form .up-sec-title,
.plg-upload-form .up-full { grid-column: 1 / -1; }
.plg-upload-form :deep(.el-select), .plg-upload-form :deep(.el-input) { width: 100%; }
.plg-upload-form :deep(.plg-inline) { width: 100%; }
.up-sec-title { margin: 4px 0 10px; padding-top: 14px; border-top: 1px solid var(--el-border-color-lighter); font-size: 13px; font-weight: 600; color: var(--el-text-color-primary); }
.up-sec-title:first-child { padding-top: 0; border-top: 0; }
.up-version { display: grid; grid-template-columns: minmax(0, 1.4fr) minmax(120px, 1fr); gap: 8px; width: 100%; }
.up-tax { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 8px; width: 100%; }
.mono { font-family: var(--el-font-family-mono, monospace); }
.w140 { width: 140px; }
.w160 { width: 160px; }
.w180 { width: 180px; }
.w200 { width: 200px; }
.w220 { width: 220px; }
.w-full { width: 100%; }
.plg-jobs-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 10px; flex-wrap: wrap; padding: 10px 12px 2px; border: 1px solid var(--el-border-color-lighter); border-radius: 10px; background: var(--el-fill-color-light); }
.batch-n { margin-top: 2px; font-size: 12px; color: var(--el-text-color-secondary); }
.plg-hint { margin-left: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.plg-file { margin-top: 4px; }
.plg-dev-tag { float: right; }
.plg-badge { margin-left: 6px; }
.plg-inline { display: flex; gap: 8px; width: 100%; flex-wrap: wrap; }
.plg-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 4px; }
.plg-cell-line { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; font-size: 12px; }
.plg-cell-err { margin-top: 4px; font-size: 12px; color: var(--el-color-danger); line-height: 1.4; word-break: break-all; }
@media (max-width: 599px) {
  .panel-head { flex-wrap: wrap; row-gap: 8px; }
  .panel-head > .muted { display: none; }
  .plg-upload-form { display: block; }
  .plg-browse-head { gap: 8px; }
  .plg-browse-head .plg-tabs { flex-basis: 100%; }
  .w140, .w160, .w180, .w200, .w220 { width: 100%; }
}
</style>
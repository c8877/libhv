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
        <div class="plg-repo-bar">
          <el-input v-model="q" size="small" placeholder="搜索名称或 ID" clearable class="repo-q">
            <template #prefix><el-icon><Search /></el-icon></template>
          </el-input>
          <span class="spacer" />
          <template v-if="sel.length">
            <span class="muted">已选 {{ sel.length }} 个</span>
            <el-button size="small" type="primary" :disabled="!canWrite" @click="openBatch">批量部署…</el-button>
          </template>
          <span v-else class="muted">共 {{ repoRows.length }} 个插件</span>
        </div>
        <!-- 版本不再是"行内下拉改整行"：行里显示最新版，多版本点「共 N 个版本」
             开抽屉，逐个版本看说明/下载/部署/删除——改下拉静默改变整行目标太隐蔽。 -->
        <el-table ref="repoTable" :data="repoRows" v-loading="loading" row-key="id" class="plg-table"
                  @selection-change="(rows) => (sel = rows)">
          <el-table-column v-if="!isPhone" type="selection" width="44" />
          <el-table-column label="插件" :min-width="isPhone ? 0 : 220">
            <template #default="{ row }">
              <div class="plg-name">{{ row.name }}</div>
              <div class="plg-id mono">{{ row.id }}</div>
              <div v-if="isPhone" class="plg-cell-sub">
                <div class="plg-cell-line">
                  <el-tag size="small" effect="plain">{{ latestVer(row)?.version || '—' }}</el-tag>
                  <span class="mono">{{ latestVer(row)?.arch }}</span>
                  <span>{{ bytes(latestVer(row)?.size) }}</span>
                  <span class="muted">{{ fmtTime(latestVer(row)?.mtime_ms) }}</span>
                </div>
                <el-button v-if="versionCount(row) > 1" link type="primary" size="small"
                           class="ver-more" @click="openVers(row)">
                  共 {{ versionCount(row) }} 个版本
                </el-button>
                <div v-if="row.description" class="plg-cell-desc">{{ row.description }}</div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="版本" width="240">
            <template #default="{ row }">
              <el-tag size="small" effect="plain">{{ latestVer(row)?.version || '—' }}</el-tag>
              <span class="mono ver-arch">{{ latestVer(row)?.arch }}</span>
              <el-button v-if="versionCount(row) > 1" link type="primary" size="small"
                         class="ver-more" @click="openVers(row)">共 {{ versionCount(row) }} 个版本</el-button>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="大小" width="92">
            <template #default="{ row }">{{ bytes(latestVer(row)?.size) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="更新时间" width="150">
            <template #default="{ row }">{{ fmtTime(latestVer(row)?.mtime_ms) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="description" label="说明" min-width="160"
                           show-overflow-tooltip />
          <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 200">
            <template #default="{ row }">
              <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onRepoAction(c, row)">
                <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                <template #dropdown>
                  <el-dropdown-menu>
                    <el-dropdown-item command="doc" :disabled="!latestVer(row)?.doc">说明</el-dropdown-item>
                    <el-dropdown-item command="download">下载</el-dropdown-item>
                    <el-dropdown-item command="deploy" :disabled="!canWrite">部署…</el-dropdown-item>
                    <el-dropdown-item command="versions" divided>共 {{ versionCount(row) }} 个版本</el-dropdown-item>
                  </el-dropdown-menu>
                </template>
              </el-dropdown>
              <template v-else>
                <el-button link type="primary" size="small" :disabled="!latestVer(row)?.doc"
                           @click="openDoc(row, latestVer(row))">说明</el-button>
                <el-button link type="primary" size="small" @click="download(row, latestVer(row))">下载</el-button>
                <el-button link type="primary" size="small" :disabled="!canWrite"
                           @click="openDeploy(row, latestVer(row))">部署…</el-button>
              </template>
            </template>
          </el-table-column>
          <template #empty>
            <el-empty :description="q ? '没有匹配的插件' : '仓库里还没有插件包。上传 .so 后填版本与说明即可。'"
                      :image-size="54" />
          </template>
        </el-table>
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
        <el-table :data="jobRows" v-loading="jobLoading" size="small" class="plg-table"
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
              <!-- 手机上错误信息没有悬停提示可看，直接折在状态下面 -->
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
                <!-- 装完直接能跳到设备上的插件界面，不用自己去设备页找 -->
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

    <!-- 批量部署 -->
    <el-dialog v-model="dp.open" title="部署到设备" :width="isPhone ? '94%' : '720px'"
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
          创建作业（{{ dp.form.devids.length }} 台）
        </el-button>
      </template>
    </el-dialog>

    <!-- 版本抽屉：一个插件的全部版本与逐版本动作，删除只在抽屉里（目标明确） -->
    <!-- 批量部署：一次把多个插件推到同一批设备。每个插件各建一个批次，
         作业仍按插件聚合，失败能逐条重试。 -->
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

    <el-drawer v-model="ver.open" :title="'版本 · ' + (ver.name || '')"
               :size="isPhone ? '100%' : '880px'">
      <div class="ver-head">
        <span class="mono muted">{{ ver.id }}</span>
        <span class="spacer" />
        <span class="muted">{{ ver.versions }} 个版本 · {{ ver.list.length }} 个构建</span>
      </div>
      <!-- 抽屉里的表也按手机规则收列：架构/大小/时间/变更记录折进版本格 -->
      <el-table :data="ver.list" size="small" class="ver-table">
        <el-table-column label="版本" :width="isPhone ? 0 : 150">
          <template #default="{ row }">
            <span class="mono">{{ row.version }}</span>
            <el-tag v-if="row.version === ver.list[0]?.version" size="small" type="success"
                    effect="plain" class="ver-latest">最新</el-tag>
            <div v-if="isPhone" class="plg-cell-sub">
              <div class="plg-cell-line">
                <span class="mono">{{ row.arch }}</span>
                <span>{{ bytes(row.size) }}</span>
                <span class="muted">{{ fmtTime(row.mtime_ms) }}</span>
              </div>
              <div v-if="row.changelog" class="plg-cell-desc">{{ row.changelog }}</div>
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
        <el-table-column v-if="!isPhone" prop="changelog" label="变更记录" min-width="120"
                         show-overflow-tooltip />
        <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 210">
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
                         @click="openDoc(ver.row, row)">说明</el-button>
              <el-button link type="primary" size="small" @click="download(ver.row, row)">下载</el-button>
              <el-button link type="primary" size="small" :disabled="!canWrite"
                         @click="openDeploy(ver.row, row)">部署…</el-button>
              <el-button link type="danger" size="small" :disabled="!canWrite"
                         @click="removeVer(ver.row, row)">删除</el-button>
            </template>
          </template>
        </el-table-column>
        <template #empty><el-empty description="没有版本" :image-size="54" /></template>
      </el-table>
    </el-drawer>

    <el-drawer v-model="doc.open" :title="'说明 · ' + (doc.title || '')"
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
// 与 plugin-design-system.md §3.4 的动词表逐字一致：卸载=unload，移除=uninstall
const ACTIONS = [
  { value: 'install', label: '安装 / 升级' },
  { value: 'load', label: '加载' },
  { value: 'enable', label: '开机自启' },
  { value: 'unload', label: '卸载' },
  { value: 'uninstall', label: '移除' },
  { value: 'reload', label: '重新加载' },
  { value: 'delete', label: '删除插件' },
  { value: 'delete_version', label: '删除版本' },
  { value: 'rollback', label: '回滚到上一版' },
  { value: 'activate', label: '切换版本' },
]
const router = useRouter()
const { isPhone } = useBreakpoint()
const canWrite = computed(() => can('plugin.write'))

const tab = ref('repo')
const loading = ref(false)
const repo = ref([])
const ver = reactive({ open: false, id: '', name: '', row: null, list: [], versions: 0 })

const jobs = ref([])
const jobLoading = ref(false)
const jobBatch = ref('')
const jobState = ref('all')
const timer = ref(null)
const JOB_STATES = [
  { label: '全部', value: 'all' },
  { label: '进行中', value: 'active' },
  { label: '失败', value: 'failed' },
]

const devices = ref([])

const up = reactive({
  open: false, saving: false, pct: 0, file: null,
  form: { id: '', label: '', version: '', arch: 'x86_64', description: '', changelog: '', doc: '' },
})
const dp = reactive({
  open: false, saving: false,
  form: { id: '', ver: '', action: 'install', devids: [] },
})
// 批量部署：选中的插件 × 设备；每个插件一个批次，不安全动作（删除/移除）不给批量入口
const BATCH_ACTIONS = ACTIONS.filter((a) => ['install', 'enable', 'load', 'unload', 'reload'].includes(a.value))
const bd = reactive({ open: false, saving: false, action: 'install', devids: [] })
const q = ref('')
const sel = ref([])
const repoTable = ref(null)
const doc = reactive({ open: false, title: '', text: '' })

// 搜索只筛本地已加载的列表：仓库是几十条的量级，不值得再走一次接口
const repoRows = computed(() => {
  const kw = q.value.trim().toLowerCase()
  if (!kw) return repo.value
  return repo.value.filter((p) =>
    (p.id || '').toLowerCase().includes(kw) ||
    (p.name || '').toLowerCase().includes(kw) ||
    (p.description || '').toLowerCase().includes(kw))
})
const activeJobs = computed(() => jobs.value.filter((j) => !isDone(j.status)).length)
// 状态分段只筛当前已取回的行（最多 200 条），够用且不用再请求
const jobRows = computed(() => {
  if (jobState.value === 'active') return jobs.value.filter((j) => !isDone(j.status))
  if (jobState.value === 'failed') return jobs.value.filter((j) => isFailed(j.status))
  return jobs.value
})
const failedHere = computed(() => jobRows.value.filter((j) => isFailed(j.status)))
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
function isFailed(st) { return st === 'failed' || st === 'timeout' }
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
// 作业失败原因先给人话，原始串在 tooltip 里（与插件加载失败的归类同一思路）
function jobError(err) {
  const e = String(err || '')
  if (/sha256 mismatch/i.test(e)) return '包校验失败（传输损坏）'
  if (/no space|ENOSPC/i.test(e)) return '设备空间不足'
  if (/forbidden|无权限|permission/i.test(e)) return '无权限'
  if (/offline|离线|不在线/i.test(e)) return '设备离线'
  if (/timeout|超时/i.test(e)) return '执行超时'
  if (/not found|不存在/i.test(e)) return '设备上没有该插件'
  return e
}

function actionLabel(a) {
  const m = Object.fromEntries(ACTIONS.map((x) => [x.value, x.label]))
  return m[a] || a
}

// 列表只显示最新版（后端按版本号倒序返回），其余版本在抽屉里
function latestVer(row) {
  return (row && row.versions && row.versions[0]) || null
}

// 一个 version 可能有多架构产物：对外说"版本数"，抽屉里再拆"构建数"
function versionCount(row) {
  return new Set((row.versions || []).map((v) => v.version)).size
}

function openVers(row) {
  ver.row = row
  ver.id = row.id
  ver.name = row.name
  ver.list = row.versions || []
  ver.versions = versionCount(row)
  ver.open = true
}

function onVerAction(cmd, v) {
  const row = ver.row
  if (cmd === 'doc') return openDoc(row, v)
  if (cmd === 'download') return download(row, v)
  if (cmd === 'deploy') return openDeploy(row, v)
  if (cmd === 'remove') return removeVer(row, v)
}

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

function openDoc(row, v) {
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
  if (cmd === 'doc') return openDoc(row, latestVer(row))
  if (cmd === 'download') return download(row, latestVer(row))
  if (cmd === 'deploy') return openDeploy(row, latestVer(row))
  if (cmd === 'versions') return openVers(row)
}

function onJobAction(cmd, row) {
  if (cmd === 'open') return openDevicePlugin(row)
  if (cmd === 'retry') return retryJob(row)
  if (cmd === 'cancel') return cancelJob(row)
}

function download(row, v) {
  if (!v) return
  window.open(v.download, '_blank')
}

async function removeVer(row, v) {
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
    await loadRepo()
    if (ver.row && ver.row.id === row.id) {
      const fresh = repo.value.find((x) => x.id === row.id)
      ver.list = fresh ? fresh.versions : []
      ver.versions = fresh ? versionCount(fresh) : 0
      if (!ver.list.length) ver.open = false
    }
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}

function openDeploy(row, v) {
  dp.form = { id: row.id, ver: '', action: 'install', devids: [] }
  const target = v || latestVer(row)
  if (target) dp.form.ver = target.version + '|' + target.arch
  else if (repo.value.length) {
    dp.form.id = repo.value[0].id
  }
  if (!dp.form.ver && deployVersions.value.length) {
    const v = deployVersions.value[0]
    dp.form.ver = v.version + '|' + v.arch
  }
  dp.open = true
  if (!devices.value.length) loadDevices()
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
      ElMessage.success(`已创建 ${batches} 个批次 · ${created} 个作业` +
        (failed.length ? ` · ${failed.length} 个插件提交失败` : ''))
      bd.open = false
      tab.value = 'jobs'
      jobBatch.value = ''
      await loadJobs()
      startPoll()
    } else {
      ElMessage.error('提交失败：' + (failed.length ? failed.join('、') : '没有可部署的插件'))
    }
    // 成功与否都清空选择：失败的插件已提示，留在勾选态反而容易重复提交
    sel.value = []
    repoTable.value && repoTable.value.clearSelection()
  } catch (e) {
    ElMessage.error('提交失败：' + (e.message || e))
  } finally {
    bd.saving = false
  }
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

// 同一批次的行相邻（按 id 倒序），用合并单元格做出"批次分组"的视觉
function batchCount(row) {
  return jobRows.value.filter((j) => j.batch_id === row.batch_id).length
}

function spanBatch({ row, columnIndex, rowIndex }) {
  if (isPhone.value || columnIndex !== 0) return
  const rows = jobRows.value
  if (rowIndex > 0 && rows[rowIndex - 1].batch_id === row.batch_id) {
    return { rowspan: 0, colspan: 0 }
  }
  return { rowspan: batchCount(row), colspan: 1 }
}

function canRetry(row) {
  return isFailed(row.status) && !!row.plugin
}

// 重试就是拿同一组参数再建一个作业：动作、版本、架构、设备都从原行取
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
    ElMessage.success(`已重试 ${created} 台` + (failed.length ? ` · ${failed.length} 台提交失败` : ''))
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
.ver-arch { margin-left: 6px; font-size: 12px; color: var(--el-text-color-secondary); }
.ver-more { margin-left: 6px; padding: 0; }
.ver-head { display: flex; align-items: baseline; gap: 8px; margin-bottom: 10px; }
.ver-latest { margin-left: 6px; }
.ver-table { width: 100%; }
.plg-repo-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; }
.repo-q { width: 240px; }
.bd-plugins { display: flex; flex-wrap: wrap; gap: 6px; }
@media (max-width: 599px) {
  .ver-more { display: block; margin: 2px 0 0; }
}
@media (max-width: 599px) {
  /* 标题 + 说明 + 两个按钮在 390px 下一行放不下：说明隐藏，按钮换到第二行 */
  .panel-head { flex-wrap: wrap; row-gap: 8px; }
  .panel-head > .muted { display: none; }
  .plg-jobs-bar { flex-wrap: wrap; row-gap: 8px; }
  .plg-jobs-bar .spacer { display: none; }
  .w160, .w140 { width: 100%; }
  .plg-repo-bar { flex-wrap: wrap; row-gap: 8px; }
  .plg-repo-bar .spacer { display: none; }
  .repo-q { width: 100%; }
  .plg-form :deep(.el-form-item__label) { width: 78px !important; }
  .plg-form :deep(.el-form-item__content) { min-width: 0; }
}
</style>

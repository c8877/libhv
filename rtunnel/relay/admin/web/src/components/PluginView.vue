<template>
  <div class="plg-view">
    <el-alert v-if="err" type="error" :closable="false" show-icon :title="err" />

    <!-- 有新版本时先给一条可操作的入口，放在页签上方：管理区在页面底部且默认收起，
         升级动作不能等用户滚到底、再展开才看得到。 -->
    <el-alert v-if="updateCount" class="plg-update-bar" type="info" :closable="false" show-icon>
      <template #default>
        <span class="plg-update-row">
          <span class="plg-update-txt">
            仓库里有 <b>{{ updateCount }}</b> 个插件可更新
            <span class="plg-sub">{{ updateNames }}</span>
          </span>
          <span class="spacer" />
          <span v-if="!online" class="plg-hint">设备离线，暂不能升级</span>
          <el-button v-else-if="canDeploy" type="primary" size="small" :loading="bulkBusy"
                     @click="upgradeAll">全部升级</el-button>
          <span v-else class="plg-hint">需要「插件仓库」写权限</span>
          <el-button link size="small" @click="openManage = ['manage']">逐项处理</el-button>
        </span>
      </template>
    </el-alert>

    <!-- 桌面：所有已安装插件平铺成一级页签，一眼能看到装了哪些。
         手机：页签会挤成两三行、把首屏占掉一半，改成下拉。 -->
    <el-tabs v-if="plugins.length && !isPhone" v-model="current" class="plg-plugins" @tab-change="onPick">
      <el-tab-pane v-for="p in plugins" :key="p.id" :name="p.id">
        <template #label>
          <span class="plg-tab">
            <span>{{ p.name }}</span>
            <!-- 未加载是按需加载的正常态，不挂标记；只有被停用才需要提示 -->
            <el-tag v-if="!p.enabled" size="small" type="warning" effect="plain">已停用</el-tag>
          </span>
        </template>
      </el-tab-pane>
    </el-tabs>
    <el-select v-else-if="plugins.length" v-model="current" class="plg-plugins-sel"
               :teleported="false" @change="onPick">
      <el-option v-for="p in plugins" :key="p.id" :value="p.id"
                 :label="p.name + (p.enabled ? '' : '（已停用）')" />
    </el-select>

    <!-- 手机：插件信息压成一行（版本 + 状态 + 分组下拉 + 更多），
         分组不再单独占一行胶囊——首屏要留给卡片。 -->
    <div v-if="selected" class="plg-meta">
      <span v-if="!isPhone" class="plg-id">{{ selected.id }}</span>
      <span class="plg-sub">{{ selected.active_version || selected.version || '—' }}</span>
      <el-tag size="small" effect="plain" :type="stateOf(selected).type">
        {{ stateOf(selected).label }}
      </el-tag>
      <el-tag v-if="selected.builtin && !isPhone" size="small" effect="plain">随包</el-tag>
      <!-- 开机自启是持久状态：不显示的话，用户没法判断重启后插件还在不在 -->
      <el-tooltip v-if="selected.enabled" content="设备重启后自动加载" placement="top">
        <el-tag size="small" effect="plain" type="success">自启</el-tag>
      </el-tooltip>
      <el-select v-if="isPhone && nav.length > 1" :model-value="cat" size="small" class="plg-group-sel"
                 @change="setCat">
        <el-option v-for="g in nav" :key="g.id" :label="g.label" :value="g.id" />
      </el-select>
      <span class="spacer" />
      <template v-if="!isPhone">
        <el-button link size="small" :disabled="!selected.has_doc" @click="openDoc(selected)">说明</el-button>
        <el-tooltip content="重新读取插件列表、版本与状态（卡片数据请用卡片上的刷新）" placement="top">
          <el-button size="small" :loading="loading" @click="loadList">重新读取</el-button>
        </el-tooltip>
      </template>
      <el-dropdown v-else trigger="click" @command="onMetaCmd">
        <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
        <template #dropdown>
          <el-dropdown-menu>
            <el-dropdown-item command="doc" :disabled="!selected.has_doc">说明</el-dropdown-item>
            <el-dropdown-item command="reload" divided>重新读取</el-dropdown-item>
          </el-dropdown-menu>
        </template>
      </el-dropdown>
    </div>
    <!-- 错误按类归档：原样打印 "插件 ABI 不兼容" 用户不知道下一步做什么 -->
    <el-alert v-if="selected && selected.error" type="warning" :closable="false" show-icon
              :title="'插件状态：' + health(selected.error).label">
      <div class="plg-health-hint">可尝试：{{ health(selected.error).hint }}</div>
      <div class="plg-health-raw mono">{{ selected.error }}</div>
    </el-alert>

    <!-- schema 在切插件时异步加载：先给骨架，避免中间闪一下空页 -->
    <el-skeleton v-if="selected && selected.has_ui && schemaLoading" :rows="6" animated class="plg-schema" />

    <!-- 插件界面来自插件的 ui_json，是静态元数据：即使还没加载也展示，
         否则「装上插件却看不到任何界面」，用户会以为安装没生效。
         按需加载下 enabled && !loaded 是正常态（页面一开就会拉起来），只有停用才提示只读。 -->
    <template v-else-if="selected && selected.has_ui">
      <el-alert v-if="!selected.enabled" type="warning" :closable="false" show-icon
                :title="'插件已停用，界面暂时只读' + (selected.error ? '：' + selected.error : '')" />
      <el-alert v-else-if="schemaWarn" type="warning" :closable="false" show-icon :title="schemaWarn" />
      <!-- 分组是插件内部的一层筛选，不是第三层页面导航：用 el-segmented 平铺，
           不占一整条页签栏，手机上也只占一行（放不下会换行）。 -->
      <el-segmented v-if="nav.length > 1 && !isPhone" :model-value="cat" :options="navOptions"
                    size="small" class="plg-cats" @change="setCat" />
      <PluginCards v-if="cards.length" :key="current" :cards="cards" :devid="devid" :is-local="isLocal"
                   :plugin-id="current" :write-ops="writeOps" :op-perms="opPerms"
                   :can-write="(canWrite || canAnyOpWrite) && selected.enabled" :available="selected.enabled"
                   :fs-sys="fsSys" :fs-empty="fsEmpty" :fs-can-edit="fsCanEdit"
                   :fs-ws-url="fsWsUrl" :fs-editor-url="fsEditorUrl"
                   @client-action="onClientAction" @loaded="onPluginLoaded" />
      <el-empty v-else-if="nav.length" :description="'「' + (groupLabel || '该分组') + '」没有界面'"
                :image-size="54" />
      <el-empty v-else description="该插件没有提供界面（只有接口）" :image-size="54" />
    </template>
    <el-empty v-else-if="selected" description="该插件没有提供界面（只有接口）" :image-size="54" />
    <el-empty v-else-if="!plugins.length && !loading" description="设备上没有安装插件" :image-size="54" />

    <!-- 管理区默认收起：先看界面，需要装/卸/回滚时再展开 -->
    <el-collapse v-if="selected || plugins.length" v-model="openManage" class="plg-manage">
      <el-collapse-item name="manage">
        <template #title>
          <span class="plg-card-t">插件管理</span>
          <span class="plg-sub">安装、加载/卸载、删除与版本切换</span>
        </template>
        <div v-if="!isLocal" class="plg-install">
          <el-input v-model="installPath" size="small" placeholder="/opt/data/files/libxxx.so 或 xxx.tar.gz" clearable />
          <el-button size="small" type="primary" :loading="installing" :disabled="!canWrite"
                     @click="install">安装</el-button>
          <span v-if="!canWrite" class="plg-hint">需要「管理插件」权限</span>
          <span v-else class="plg-hint">安装包需先上传到设备文件目录</span>
        </div>
        <el-table :data="plugins" size="small" class="plg-table" :row-class-name="rowClassName">
          <el-table-column prop="id" label="ID" width="120" />
          <el-table-column prop="name" label="名称" min-width="140" show-overflow-tooltip />
          <el-table-column prop="version" label="版本" width="110" />
          <el-table-column label="状态" width="100">
            <template #default="{ row }">
              <el-tooltip v-if="row.error" :content="row.error" placement="top">
                <el-tag size="small" effect="plain" type="warning">{{ health(row.error).label }}</el-tag>
              </el-tooltip>
              <el-tooltip v-else-if="!row.loaded && row.enabled" :content="stateHint(row)" placement="top">
                <el-tag size="small" effect="plain" :type="stateOf(row).type">{{ stateOf(row).label }}</el-tag>
              </el-tooltip>
              <el-tag v-else size="small" effect="plain" :type="stateOf(row).type">
                {{ stateOf(row).label }}
              </el-tag>
            </template>
          </el-table-column>
          <el-table-column label="来源" width="80">
            <template #default="{ row }">{{ row.builtin ? '随包' : '安装' }}</template>
          </el-table-column>
          <!-- 仓库列：先给可点的「可更新」，确认后整格变成半透明进度条，
               文字压在填充上；只有这一行变化，不影响同一批的其它插件 -->
          <el-table-column label="仓库" width="160">
            <template #default="{ row }">
              <el-progress v-if="jobOf(row.id)" class="plg-bar"
                           :percentage="Math.max(0, barPct(jobOf(row.id)))"
                           :indeterminate="barPct(jobOf(row.id)) < 0"
                           :stroke-width="24" :text-inside="true"
                           :format="() => phaseText(jobOf(row.id))" />
              <template v-else-if="errOf(row.id)">
                <span class="plg-fail" :title="errOf(row.id)">升级失败</span>
                <el-button link size="small" type="primary" :disabled="!canDeploy || !online"
                           @click="openUpgrade(row)">重试</el-button>
              </template>
              <el-button v-else-if="updateOf(row.id)" size="small" type="danger" plain
                         :disabled="!canDeploy || !online" @click="openUpgrade(row)">
                可更新 {{ updateOf(row.id) }}
              </el-button>
              <span v-else-if="repoLoaded" class="plg-hint">已是最新</span>
              <span v-else class="plg-hint">—</span>
            </template>
          </el-table-column>
          <el-table-column label="开机自启" width="96">
            <template #default="{ row }">
              <el-switch :model-value="row.enabled" size="small" :disabled="!canManage"
                         @change="(v) => setEnabled(row, v)" />
            </template>
          </el-table-column>
          <el-table-column label="操作" width="270" fixed="right">
            <template #default="{ row }">
              <el-button link size="small" type="primary" :disabled="!canManage || row.loaded"
                         @click="action(row, 'plugin_load', '加载')">加载</el-button>
              <el-button link size="small" :disabled="!canManage || !row.loaded"
                         @click="action(row, 'plugin_unload', '卸载')">卸载</el-button>
              <el-button link size="small" :disabled="!canManage || !row.loaded"
                         @click="action(row, 'plugin_reload', '重新加载')">重新加载</el-button>
              <el-button link size="small" :disabled="!row.has_doc" @click="openDoc(row)">说明</el-button>
              <el-button link size="small" type="danger" :disabled="!canManage || row.builtin"
                         @click="remove(row)">移除</el-button>
            </template>
          </el-table-column>
          <template #empty><el-empty description="还没有插件" :image-size="46" /></template>
        </el-table>

        <div v-if="isLocal" class="plg-hint plg-local-hint">
          本地页只做设备控制；插件的安装、卸载与版本切换请在管理台的「文件与升级 → 插件」里做。
        </div>

        <div v-if="selected" class="plg-ver-h">
          <span class="plg-card-t">版本</span>
          <span class="plg-sub">当前 {{ selected.active_version || selected.version || '—' }}
            <template v-if="selected.previous_version"> · 上一版 {{ selected.previous_version }}</template>
          </span>
          <span class="spacer" />
          <el-button link type="primary" size="small" :loading="verLoading" @click="loadVersions">刷新</el-button>
        </div>
        <el-table v-if="selected" :data="selected.versions || []" size="small" class="plg-table">
          <el-table-column prop="version" label="版本" width="150" />
          <el-table-column label="来源" width="90">
            <template #default="{ row }">{{ row.builtin ? '随包' : '安装' }}</template>
          </el-table-column>
          <el-table-column label="状态" width="100">
            <template #default="{ row }">
              <el-tag v-if="row.active" type="success" size="small">当前</el-tag>
              <el-tag v-else-if="row.version === selected.previous_version" type="warning" size="small">上一版</el-tag>
            </template>
          </el-table-column>
          <el-table-column prop="installed_at" label="安装时间" min-width="160">
            <template #default="{ row }">{{ fmtTime(row.installed_at) }}</template>
          </el-table-column>
          <el-table-column label="操作" width="150" fixed="right">
            <template #default="{ row }">
              <el-button link size="small" type="primary" :disabled="!canManage || row.active"
                         @click="switchVersion(row)">切换</el-button>
              <el-button link size="small" type="danger" :disabled="!canManage || row.active || row.builtin"
                         @click="removeVersion(row)">删除</el-button>
            </template>
          </el-table-column>
          <template #empty><el-empty description="没有版本信息（旧布局插件）" :image-size="42" /></template>
        </el-table>
      </el-collapse-item>
    </el-collapse>

    <!-- 升级确认：把「装什么、装到哪、会发生什么」写清楚再动手 -->
    <el-dialog v-model="upg.open" title="升级插件" width="560px" :close-on-click-modal="false">
      <div class="upg-head">
        <span class="upg-name">{{ upg.name }}</span>
        <span class="plg-id">{{ upg.id }}</span>
      </div>
      <el-descriptions :column="1" border size="small" class="upg-desc">
        <el-descriptions-item label="版本">
          <span class="upg-from">{{ upg.from || '未知' }}</span>
          <span class="upg-arrow">→</span>
          <el-tag size="small" type="primary" effect="dark">{{ upg.to }}</el-tag>
          <span v-if="upg.arch" class="plg-sub upg-arch">{{ upg.arch }}</span>
        </el-descriptions-item>
        <el-descriptions-item label="目标设备">
          <span class="mono">{{ devid }}</span>
        </el-descriptions-item>
        <el-descriptions-item label="过程">
          从仓库下载 → 推送到设备并校验 SHA256 → 安装为新版本后重载
        </el-descriptions-item>
      </el-descriptions>
      <div class="upg-log">
        <div class="plg-card-t">更新说明</div>
        <div class="upg-log-body">{{ upg.changelog || '该版本没有填写更新说明' }}</div>
      </div>
      <el-alert type="warning" :closable="false" show-icon
                title="升级期间该插件界面会短暂不可用；失败时保留当前版本，不会把插件弄丢。" />
      <template #footer>
        <el-button @click="upg.open = false">取消</el-button>
        <el-button type="primary" :loading="upg.busy" :disabled="!online" @click="doUpgrade">立即升级</el-button>
      </template>
    </el-dialog>

    <el-drawer v-model="docOpen" :title="'说明 · ' + (docTitle || '')" :size="isPhone ? '100%' : '640px'">
      <MarkdownView v-if="docText" :source="docText" />
      <el-empty v-else description="该插件没有提供说明文档" :image-size="54" />
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { timeShort as fmtTime, cmpVersion } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import PluginCards from '@/components/plugin/PluginCards.vue'
import { schemaNote } from '@/shared/plugin-schema.js'

const { isPhone } = useBreakpoint()

const props = defineProps({
  devid: { type: String, required: true },
  isLocal: { type: Boolean, default: false },
  plugin: { type: String, default: '' },
  // 插件内分组：深链（外设/网关面板跳进来）指定，日常由用户点选
  group: { type: String, default: '' },
  // 页签被激活时重新拉一次：插件可能是在插件中心/别的会话里装的
  active: { type: Boolean, default: true },
  // 设备架构（relay 的 caps_arch），用来挑仓库里同架构的版本；空则取任意架构
  arch: { type: String, default: '' },
  // 设备在线状态：离线时任务会直接失败，升级入口提前禁用
  online: { type: Boolean, default: true },
  // fs 卡片复用设备详情「文件」页签，设备能力与连接参数从 DeviceView 透传
  fsSys: { type: Object, default: null },
  fsEmpty: { type: String, default: '' },
  fsCanEdit: { type: Boolean, default: false },
  fsWsUrl: { type: String, default: '' },
  fsEditorUrl: { type: String, default: '' },
})
const emit = defineEmits(['plugin', 'group', 'action'])

const plugins = ref([])
const current = ref(props.plugin)
const cat = ref('')
const schema = ref(null)
const schemaVer = ref(0)
const loading = ref(false)
const err = ref('')
const installPath = ref('')
const installing = ref(false)
const verLoading = ref(false)
const docOpen = ref(false)
const docText = ref('')
const docTitle = ref('')
const openManage = ref([])
// 仓库里每个插件的最新版本：{ id: { version, arch, changelog } }
const repoLatest = ref({})
const repoLoaded = ref(false)
const schemaLoading = ref(false)
// 本地页没有账号体系，但「人就在设备旁边」时的设备控制（服务启停、GPIO、Wi-Fi…）
// 必须可用；插件包管理（安装/卸载/回滚）仍走管理台。
const canWrite = computed(() => (props.isLocal ? true : can('device.plugin.write')))
// 从仓库升级走 relay 的插件部署接口，要的是仓库写权限，不是设备侧权限
const canDeploy = computed(() => !props.isLocal && can('plugin.write'))
// 装包/拆包/切版本要 relay 的仓库与部署作业，本地页只读
const canManage = computed(() => !props.isLocal && canWrite.value)
// 正在升级的插件：id -> { batch, status, phase }。有值就在「仓库」列显示阶段，
// 不弹全局进度条——设备页可能同时升级多个插件，各自显示更清楚。
const upgrading = ref({})
// 失败原因按插件留存：行内显示「升级失败 + 重试」，悬停看 relay 给的原始原因
const upgradeErr = ref({})
const bulkBusy = ref(false)
const upg = ref({ open: false, id: '', name: '', from: '', to: '', arch: '', changelog: '', busy: false })
let alive = true
// 切插件/刷新时旧请求可能晚于新请求返回：每次加载发序号，只有最新请求能改界面，
// 否则会在新插件页签下显示上一个插件的 schema/版本/说明。
let listSeq = 0
let schemaSeq = 0
let verSeq = 0
let docSeq = 0
onBeforeUnmount(() => { alive = false })

const selected = computed(() => plugins.value.find((p) => p.id === current.value) || null)
// schema 两种写法都支持：多分组用 nav，单页插件可以直接给顶层 cards。
const nav = computed(() => {
  const sc = schema.value
  if (!sc) return []
  if (Array.isArray(sc.nav)) return sc.nav
  if (Array.isArray(sc.cards)) return [{ id: 'main', label: sc.title || '界面', cards: sc.cards }]
  return []
})
// el-segmented 的选项：分组 id 作为值，分组名作为显示文本
const navOptions = computed(() => nav.value.map((g) => ({ label: g.label || g.id, value: g.id })))
const writeOps = computed(() => ((selected.value && selected.value.ops) || [])
  .filter((o) => o.write).map((o) => o.name))
// 写 op 的权限点由插件声明（缺省 device.plugin.write），如监控采样用 device.metrics.write；
// 只要当前账号能执行任一写 op，卡片就交给 PluginCards 再按 op 逐项判断按钮可用性。
const opPerms = computed(() => {
  const m = {}
  for (const o of ((selected.value && selected.value.ops) || [])) {
    if (o.write) m[o.name] = o.perm || 'device.plugin.write'
  }
  return m
})
const canAnyOpWrite = computed(() => {
  if (props.isLocal) return true
  return Object.values(opPerms.value).some((p) => can(p))
})
const groupLabel = computed(() => {
  const g = nav.value.find((x) => x.id === cat.value)
  return g ? g.label : ''
})
const cards = computed(() => {
  const g = nav.value.find((x) => x.id === cat.value) || nav.value[0]
  return (g && Array.isArray(g.cards)) ? g.cards : []
})
// 界面 schema 比本管理台新时提示一次；仍在能识别范围内尽量渲染
const schemaWarn = computed(() => schemaNote(schemaVer.value))

// 版本比较：按数字段依次比，忽略 -rc/.post 之类后缀。仓库与设备上的版本号
// 都是 <major>.<minor>.<patch>，缺段按 0 处理。

// 设备上这个插件当前生效的版本（安装版本优先，随包版本也要参与比较）
function activeVer(row) {
  return row.active_version || row.version || ''
}

// 仓库里同架构的最新版本；设备架构未知时不按架构过滤，避免漏报
function updateOf(id) {
  const row = plugins.value.find((p) => p.id === id)
  const latest = repoLatest.value[id]
  if (!row || !latest || !latest.version) return ''
  if (cmpVersion(latest.version, activeVer(row)) <= 0) return ''
  return latest.version
}

const updateCount = computed(() => plugins.value.filter((p) => updateOf(p.id)).length)
// 升到哪一个版本：仓库最新版 + 对应架构，确认框和部署请求都用这一份
const updateNames = computed(() => plugins.value.filter((p) => updateOf(p.id))
  .map((p) => (p.name || p.id) + ' ' + updateOf(p.id)).join('、'))

function jobOf(id) {
  return upgrading.value[id] || null
}

function errOf(id) {
  return upgradeErr.value[id] || ''
}

// 只有推送阶段有真实百分比；排队/安装是不确定进度，用满格条纹动画
function barPct(j) {
  if (!j || j.status !== 'running' || j.phase !== 'pushing') return -1
  const n = Number(j.pct)
  return Number.isFinite(n) && n > 0 ? Math.min(100, n) : -1
}

function phaseText(j) {
  if (!j) return ''
  if (j.status === 'queued') return '排队中'
  if (j.phase === 'pushing') {
    const p = barPct(j)
    return p < 0 ? '推送中' : '推送中 ' + p + '%'
  }
  if (j.phase === 'installing') return '安装中'
  return '升级中'
}

function rowClassName({ row }) {
  // 升级中不要留淡红底，半透明主色条压在行底上才干净
  if (upgrading.value[row.id]) return 'plg-row-busy'
  return updateOf(row.id) ? 'plg-row-update' : ''
}

// 页签顺序由插件自己声明（ui_json.order，缺省 100）：加插件只改它自己的 schema，
// 不用再回来维护一张排列表。
function sortPlugins(items) {
  const rank = (x) => (Number.isFinite(Number(x.order)) ? Number(x.order) : 100)
  return items.slice().sort((a, b) => rank(a) - rank(b) || String(a.id).localeCompare(String(b.id)))
}

function call(op, params) {
  return Api.post('/api/v1/agents/' + encodeURIComponent(props.devid) + '/plugin', { op, params: params || {} })
}

// 仓库版本只用于「可更新」提示：本地页没有 relay 仓库，直接跳过；
// 没有 plugin.read 权限的账号也看不到，避免把 403 当成错误弹出来。
async function loadRepo() {
  if (props.isLocal || !can('plugin.read')) return
  try {
    const r = await Api.get('/api/v1/plugins')
    const items = (r && r.items) || []
    const map = {}
    const arch = props.arch || ''
    for (const it of items) {
      let best = null
      for (const v of it.versions || []) {
        if (arch && v.arch !== arch && v.arch !== 'all') continue
        if (!best || cmpVersion(v.version, best.version) > 0) best = v
      }
      if (best) map[it.id] = { version: best.version, arch: best.arch, changelog: best.changelog || '' }
    }
    repoLatest.value = map
    repoLoaded.value = true
  } catch (e) {
    // 仓库读不到不影响设备侧操作，静默降级成「—」
    repoLatest.value = {}
    repoLoaded.value = false
  }
}

async function loadList() {
  const seq = ++listSeq
  loading.value = true
  err.value = ''
  try {
    const r = await call('plugin_list')
    if (seq !== listSeq) return
    if (!r || r.ok !== true) {
      err.value = (r && r.error) || '读取插件列表失败'
      return
    }
    plugins.value = sortPlugins((r.data && r.data.items) || [])
    const ids = plugins.value.map((p) => p.id)
    const before = current.value
    if (!ids.includes(current.value)) {
      const want = props.plugin && ids.includes(props.plugin) ? props.plugin
        : (ids.includes('sysop-host') ? 'sysop-host' : (ids[0] || ''))
      current.value = want
    }
    // 切了插件时交给 watch(current) 拉 schema，避免一次列表刷两次请求
    if (before === current.value) await loadSchema()
    if (seq === listSeq && selected.value) await loadVersions()
  } catch (e) {
    if (seq === listSeq) err.value = e.message || String(e)
  } finally {
    if (seq === listSeq) loading.value = false
  }
}

async function loadSchema() {
  const seq = ++schemaSeq
  const id = current.value
  schema.value = null
  schemaVer.value = 0
  cat.value = ''
  err.value = ''
  if (!id) {
    schemaLoading.value = false
    return
  }
  const p = plugins.value.find((x) => x.id === id)
  if (!p || !p.has_ui) {
    schemaLoading.value = false
    return
  }
  schemaLoading.value = true
  try {
    const r = await call('plugin_schema', { id })
    if (seq !== schemaSeq || current.value !== id) return
    if (!r || r.ok !== true) {
      err.value = (r && r.error) || '读取插件界面失败'
      return
    }
    schema.value = (r.data && r.data.schema) || {}
    schemaVer.value = (r.data && r.data.schema_version) || (schema.value && schema.value.schema_version) || 0
    const want = props.group && nav.value.some((g) => g.id === props.group) ? props.group : ''
    cat.value = want || (nav.value[0] ? nav.value[0].id : '')
  } finally {
    if (seq === schemaSeq) schemaLoading.value = false
  }
}

async function action(row, op, label) {
  try {
    const r = await call(op, { id: row.id })
    if (!r || r.ok !== true) {
      ElMessage.error((r && r.error) || (label + '失败'))
      return
    }
    ElMessage.success(label + '成功')
    await loadList()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

async function remove(row) {
  try {
    await ElMessageBox.confirm('移除插件 ' + row.id + '？版本文件会从设备上删除。', '移除插件', { type: 'warning' })
  } catch (e) {
    return
  }
  await action(row, 'plugin_delete', '移除')
}

async function setEnabled(row, v) {
  const r = await call(v ? 'plugin_enable' : 'plugin_unload', { id: row.id })
  if (!r || r.ok !== true) {
    ElMessage.error((r && r.error) || '操作失败')
    return
  }
  ElMessage.success(v ? '已设为默认加载' : '已停止加载（文件保留）')
  await loadList()
}

// 按需加载：卡片第一次调用成功就说明插件已被拉起，只把列表里的 loaded/idle_ms/enabled 刷一遍，
// 不重拉 schema、不重置分组，避免页面闪动
async function onPluginLoaded() {
  const seq = listSeq
  try {
    const r = await call('plugin_list')
    if (!r || r.ok !== true || seq !== listSeq) return
    const map = {}
    for (const it of (r.data && r.data.items) || []) map[it.id] = it
    for (const p of plugins.value) {
      const s = map[p.id]
      if (!s) continue
      p.loaded = s.loaded
      p.idle_ms = s.idle_ms
      p.enabled = s.enabled
    }
  } catch (e) {
    // 状态刷新失败不影响卡片本身
  }
}

async function loadVersions() {
  if (!selected.value) return
  const id = selected.value.id
  const seq = ++verSeq
  verLoading.value = true
  try {
    const r = await call('plugin_versions', { id })
    if (seq !== verSeq) return
    if (r && r.ok && r.data) {
      const idx = plugins.value.findIndex((p) => p.id === id)
      if (idx >= 0) {
        plugins.value[idx].versions = r.data.items || []
        plugins.value[idx].active_version = r.data.active_version || ''
        plugins.value[idx].previous_version = r.data.previous_version || ''
      }
    }
  } finally {
    if (seq === verSeq) verLoading.value = false
  }
}

async function switchVersion(row) {
  try {
    await ElMessageBox.confirm('切换到版本 ' + row.version + ' 并重新加载插件？', '切换版本', { type: 'warning' })
  } catch (e) {
    return
  }
  const r = await call('plugin_activate', { id: selected.value.id, version: row.version })
  if (!r || r.ok !== true) {
    ElMessage.error((r && r.error) || '切换失败')
    return
  }
  ElMessage.success('已切换到 ' + row.version)
  await loadList()
}

async function removeVersion(row) {
  try {
    await ElMessageBox.confirm('删除版本 ' + row.version + '？该版本的 .so 会被移除。', '删除版本', { type: 'warning' })
  } catch (e) {
    return
  }
  const r = await call('plugin_delete_version', { id: selected.value.id, version: row.version })
  if (!r || r.ok !== true) {
    ElMessage.error((r && r.error) || '删除失败')
    return
  }
  ElMessage.success('已删除')
  await loadList()
}

async function openDoc(row) {
  const seq = ++docSeq
  docTitle.value = row.name || row.id
  docText.value = ''
  docOpen.value = true
  const r = await call('plugin_doc', { id: row.id })
  if (seq !== docSeq) return
  if (r && r.ok && r.data) docText.value = r.data.doc || ''
}

async function install() {
  if (!installPath.value.trim()) return
  installing.value = true
  try {
    const r = await call('plugin_install', { path: installPath.value.trim() })
    const newId = (r && r.data && r.data.id) || ''
    // 装上了但加载失败时也要选中它：这样能看到它的界面与具体错误，
    // 而不是停在原来那个插件上、以为安装没成功。
    if (!r || r.ok !== true) {
      ElMessage.error((r && r.error) || '安装失败')
      if (newId) {
        installPath.value = ''
        current.value = newId
        await loadList()
      }
      return
    }
    const newVer = (r.data && r.data.version) || ''
    ElMessage.success('已安装' + (newVer ? ' ' + newVer : ''))
    installPath.value = ''
    if (newId) current.value = newId
    await loadList()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    installing.value = false
  }
}

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms))
}

function setJob(id, v) {
  upgrading.value = { ...upgrading.value, [id]: v }
}

function dropJob(id) {
  const m = { ...upgrading.value }
  delete m[id]
  upgrading.value = m
}

// 建一条 install 任务：relay 会把仓库里的包推到设备 plugins/stage，
// 再由设备上的插件运行时安装并切到新版本。返回 batch_id 用于轮询。
async function startInstall(id, version, arch) {
  const r = await Api.post('/api/v1/plugins/deploy', {
    action: 'install', id, version, arch, devids: [props.devid],
  })
  if (!r || r.ok !== true) throw new Error((r && r.error) || '创建升级任务失败')
  const data = r.data || {}
  if (!data.created) {
    const sk = (data.skipped || [])[0]
    throw new Error((sk && sk.error) || '没有创建任务（检查设备与权限）')
  }
  return data.batch_id || ''
}

// 轮询到终态，过程中把阶段写回行内。quiet 给批量升级用，避免逐个弹成功提示。
async function watchJob(id, batch, quiet) {
  setJob(id, { batch, status: 'queued', phase: '', pct: -1 })
  const deadline = Date.now() + 200000
  while (alive && Date.now() < deadline) {
    await sleep(800)
    let j = null
    try {
      const r = await Api.get('/api/v1/plugins/jobs?batch=' + encodeURIComponent(batch))
      j = ((r && r.items) || []).find((x) => x.plugin === id) || null
    } catch (e) {
      continue
    }
    if (!j) continue
    if (['success', 'failed', 'timeout', 'canceled'].includes(j.status)) {
      dropJob(id)
      if (j.status === 'success') {
        clearErr(id)
        if (!quiet) ElMessage.success((j.plugin || id) + ' 已升级到 ' + (j.version || ''))
        await loadList()
      } else {
        setErr(id, j.error || ('任务状态 ' + j.status))
        ElMessage.error((j.plugin || id) + ' 升级失败：' + (j.error || j.status))
      }
      return j
    }
    setJob(id, { batch, status: j.status, phase: j.phase, pct: j.pct })
  }
  dropJob(id)
  setErr(id, '升级超时，请到「文件与升级 → 插件」查看任务')
  ElMessage.error(id + ' 升级超时，请到「文件与升级 → 插件」查看任务')
  return null
}

function setErr(id, msg) {
  upgradeErr.value = { ...upgradeErr.value, [id]: msg }
}

function clearErr(id) {
  if (!upgradeErr.value[id]) return
  const m = { ...upgradeErr.value }
  delete m[id]
  upgradeErr.value = m
}

function openUpgrade(row) {
  const latest = repoLatest.value[row.id] || {}
  clearErr(row.id)
  upg.value = {
    open: true, id: row.id, name: row.name || row.id, from: activeVer(row),
    to: latest.version || '', arch: latest.arch || props.arch || '',
    changelog: latest.changelog || '', busy: false,
  }
}

async function doUpgrade() {
  if (!upg.value.to) return
  upg.value.busy = true
  try {
    const batch = await startInstall(upg.value.id, upg.value.to, upg.value.arch)
    const { id } = upg.value
    upg.value.open = false
    watchJob(id, batch)
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    upg.value.busy = false
  }
}

async function upgradeAll() {
  const rows = plugins.value.filter((p) => updateOf(p.id))
  if (!rows.length || bulkBusy.value) return
  if (!props.online) {
    ElMessage.warning('设备离线，升级需要设备在线')
    return
  }
  const names = rows.map((p) => p.name || p.id).join('、')
  try {
    await ElMessageBox.confirm(
      '将把 ' + rows.length + ' 个插件升级到仓库最新版：' + names +
        '。升级期间相关界面会短暂不可用，失败时保留当前版本。',
      '升级插件', { type: 'warning', confirmButtonText: '开始升级' })
  } catch (e) {
    return
  }
  bulkBusy.value = true
  const tasks = []
  for (const p of rows) {
    const latest = repoLatest.value[p.id] || {}
    clearErr(p.id)
    try {
      const batch = await startInstall(p.id, latest.version, latest.arch || props.arch || '')
      tasks.push(watchJob(p.id, batch, true))
    } catch (e) {
      setErr(p.id, e.message || String(e))
      ElMessage.error((p.name || p.id) + '：' + (e.message || e))
    }
  }
  const done = await Promise.all(tasks)
  const ok = done.filter((x) => x && x.status === 'success').length
  if (ok === rows.length) ElMessage.success('已升级 ' + ok + ' 个插件')
  else if (ok) ElMessage.warning('升级完成 ' + ok + '/' + rows.length + '，其余失败见提示')
  bulkBusy.value = false
}

// 只有用户点页签才写 URL；程序化选默认插件（含深链纠正）不产生历史记录
// 手机端 meta 行的「更多」：说明/重读状态
// 插件加载失败的错误归成几类，每类给一句能执行的建议。
// 原始字符串来自 agent/plugin/plugin_manager.cpp，新增错误串要同步补这里。
const HEALTH_RULES = [
  [/文件不存在/, '文件缺失', '重新部署该版本（仓库 → 部署…）'],
  [/ABI 不兼容/, 'ABI 不匹配', '安装与设备架构匹配的新版本'],
  [/缺少 rt_plugin_entry/, '不是有效的插件包', '重新打包上传（缺少入口符号）'],
  [/rt_plugin_init 返回/, '初始化失败', '查看设备日志后「重新加载」，仍失败则回滚上一版'],
  [/id 与安装目录不一致/, '版本目录损坏', '删除该版本后重新部署'],
  [/ui_json 超过/, '界面定义过大', '精简插件 schema（上限 256KB）'],
  [/包被截断|解压失败/, '包损坏', '重新上传插件包'],
]
function health(err) {
  const e = String(err || '')
  for (const [re, label, hint] of HEALTH_RULES) {
    if (re.test(e)) return { label, hint }
  }
  return { label: '加载失败', hint: '先「重新加载」，仍失败则回滚到上一版并查设备日志' }
}

// 按需加载的三态：已加载 / 空闲待命（enabled 但已被回收，下次调用自动拉起）/ 已停用。
// agent 侧只卸载不改 enabled，所以「待命」是正常态而不是故障。
function stateOf(row) {
  if (row && row.loaded) return { label: '已加载', type: 'success' }
  if (row && row.enabled) return { label: '空闲待命', type: 'info' }
  return { label: '已停用', type: 'warning' }
}

function stateHint(row) {
  const idle = Number(row && row.idle_ms)
  const mins = Number.isFinite(idle) && idle > 0 ? Math.round(idle / 60000) : 0
  return '页面打开时自动加载；' + (mins ? '已空闲约 ' + mins + ' 分钟，' : '') +
    '长时间不用会自动卸载以回收内存'
}

function onMetaCmd(cmd) {
  if (cmd === 'doc') return openDoc(selected.value)
  if (cmd === 'reload') return loadList()
}

function onPick(id) {
  emit('plugin', id || '')
}
// 插件结果里的「接入」这类动作由管理台执行（设备上没有部署能力）
function onClientAction(e) {
  emit('action', e)
}
function setCat(id) {
  const v = id || ''
  if (v === cat.value) return
  cat.value = v
  emit('group', v)
}

watch(current, () => {
  loadSchema()
})
watch(() => props.active, (on) => { if (on) { loadList(); loadRepo() } })
// 设备详情页在同一个组件里切设备时 arch 会变；仓库最新版是按架构挑的，
// 不跟着重算就会出现「armv7l 设备看不到 x86 那份新版本」的漏报。
watch([() => props.devid, () => props.arch], () => {
  if (!props.active) return
  // 切设备后插件列表/界面也属于新设备；只重拉仓库会继续显示上一台设备的插件与卡片
  loadList()
  loadRepo()
})
// 分组深链：同一个插件下换分组（外设的不同类别）不走 loadSchema
// 分组深链：URL 不带 group 时回到该插件的第一个分组，别让界面停在上一层的选择上
watch(() => props.group, (v) => {
  if (!nav.value.length) return
  const want = v && nav.value.some((g) => g.id === v) ? v : nav.value[0].id
  if (want !== cat.value) cat.value = want
})
watch(() => props.plugin, (v) => {
  const ids = plugins.value.map((x) => x.id)
  const next = v && ids.includes(v) ? v : (ids.includes('sysop-host') ? 'sysop-host' : (ids[0] || ''))
  if (next && next !== current.value) current.value = next
})

onMounted(() => { loadList(); loadRepo() })
defineExpose({ reload: loadList })
</script>

<style scoped>
.plg-view { display: flex; flex-direction: column; gap: 12px; }
.plg-plugins { margin-bottom: -6px; }
.plg-plugins-sel { width: 100%; max-width: 360px; }
.plg-local-hint { display: block; padding: 6px 0; }
/* 分组切换：比页签轻一档，提示这里是「筛选当前插件的分组」而不是换页面 */
.plg-cats { max-width: 100%; flex-wrap: wrap; }
.plg-cats :deep(.el-segmented__item) { font-size: 12px; }
.plg-tab { display: inline-flex; align-items: center; gap: 6px; }
.plg-meta { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.plg-group-sel { width: 120px; }
.plg-health-hint { margin-top: 2px; font-size: 12px; }
.plg-health-raw { margin-top: 4px; font-size: 12px; opacity: 0.75; word-break: break-all; }
.plg-id { font-family: var(--el-font-family-mono, monospace); font-size: 12px; color: var(--el-text-color-secondary); }
.spacer { flex: 1; }
.plg-manage { margin-top: 4px; }
.plg-ver-h { display: flex; align-items: baseline; gap: 8px; margin: 12px 0 8px; }
.plg-card { border: 1px solid var(--el-border-color-light); border-radius: 8px; padding: 12px 14px; }
.plg-card-h { display: flex; align-items: baseline; gap: 8px; margin-bottom: 8px; }
.plg-card-t { font-weight: 600; }
.plg-sub { color: var(--el-text-color-secondary); font-size: 12px; }
.plg-install { display: flex; align-items: center; gap: 8px; margin-bottom: 10px; }
.plg-install .el-input { max-width: 420px; }
.plg-hint { color: var(--el-text-color-secondary); font-size: 12px; }
.plg-table { width: 100%; }
.plg-schema { padding: 8px 2px; }
/* 可更新的入口放在管理区外面：管理区默认收起，升级动作不能被藏住（el-alert 承载提示） */
.plg-update-bar :deep(.el-alert__description) { margin: 0; }
.plg-update-row { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.plg-update-txt { font-size: 13px; }
.plg-update-txt b { font-weight: 650; }
/* 行内进度：el-progress 负责条与文字（text-inside），只给单元格留一点宽度约束 */
.plg-bar { width: 100%; }
.plg-fail { color: var(--el-color-danger); font-size: 12px; margin-right: 4px; }
:deep(.plg-row-busy) td { background: transparent !important; }
/* 有新版本的行整行淡红底，配合「可更新」按钮，扫一眼就能找到 */
:deep(.plg-row-update) td { background: var(--el-color-danger-light-9) !important; }
:deep(.plg-row-update:hover) td { background: var(--el-color-danger-light-8) !important; }
.upg-head { display: flex; align-items: baseline; gap: 8px; margin-bottom: 10px; }
.upg-name { font-size: 15px; font-weight: 600; }
.upg-desc { margin-bottom: 12px; }
.upg-from { font-family: var(--el-font-family-mono, monospace); }
.upg-arrow { margin: 0 6px; color: var(--el-text-color-secondary); }
.upg-arch { margin-left: 6px; }
.upg-log { margin-bottom: 12px; }
.upg-log-body { margin-top: 6px; padding: 10px 12px; border: 1px solid var(--el-border-color-lighter);
  border-radius: 8px; background: var(--el-fill-color-lighter); white-space: pre-line;
  font-size: 13px; }
</style>

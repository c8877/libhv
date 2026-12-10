<template>
  <div class="plg-view">
    <el-alert v-if="err" type="error" :closable="false" show-icon :title="err" />

    <!-- 所有已安装插件平铺成一级页签：不藏在下拉框里，一眼能看到装了哪些 -->
    <el-tabs v-if="plugins.length" v-model="current" class="plg-plugins" @tab-change="onPick">
      <el-tab-pane v-for="p in plugins" :key="p.id" :name="p.id">
        <template #label>
          <span class="plg-tab">
            <span>{{ p.name }}</span>
            <el-tag v-if="!p.loaded" size="small" type="info" effect="plain">未加载</el-tag>
          </span>
        </template>
      </el-tab-pane>
    </el-tabs>

    <div v-if="selected" class="plg-meta">
      <span class="plg-id">{{ selected.id }}</span>
      <span class="plg-sub">{{ selected.active_version || selected.version || '—' }}</span>
      <el-tag size="small" effect="plain" :type="selected.loaded ? 'success' : 'info'">
        {{ selected.loaded ? '已加载' : '未加载' }}
      </el-tag>
      <el-tag v-if="selected.builtin" size="small" effect="plain">随包</el-tag>
      <span class="spacer" />
      <el-button link size="small" :disabled="!selected.has_doc" @click="openDoc(selected)">说明</el-button>
      <el-button size="small" :loading="loading" @click="loadList">刷新</el-button>
    </div>
    <el-alert v-if="selected && selected.error" type="warning" :closable="false" show-icon
              :title="'插件状态：' + selected.error" />

    <!-- schema 在切插件时异步加载：先给骨架，避免中间闪一下空页 -->
    <el-skeleton v-if="selected && selected.has_ui && schemaLoading" :rows="6" animated class="plg-schema" />

    <!-- 插件界面来自插件的 ui_json，是静态元数据：即使还没加载也展示，
         否则「装上插件却看不到任何界面」，用户会以为安装没生效。 -->
    <template v-else-if="selected && selected.has_ui">
      <el-alert v-if="!selected.loaded" type="warning" :closable="false" show-icon
                :title="'插件未加载，界面暂时只读' + (selected.error ? '：' + selected.error : '')" />
      <el-tabs v-if="nav.length > 1" v-model="cat" class="plg-tabs">
        <el-tab-pane v-for="g in nav" :key="g.id" :label="g.label" :name="g.id" />
      </el-tabs>
      <PluginCards v-if="cards.length" :cards="cards" :devid="devid" :is-local="isLocal"
                   :plugin-id="current" :write-ops="writeOps"
                   :can-write="canWrite && selected.loaded" :available="selected.loaded" />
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
        <el-alert v-if="updateCount" class="plg-update-tip" type="warning" :closable="false" show-icon
                  :title="'仓库里有 ' + updateCount + ' 个插件的新版本，可在这里选中版本切换，或到「文件与升级 → 插件」批量部署'" />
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
              <el-tag size="small" effect="plain" :type="row.loaded ? 'success' : (row.enabled ? 'warning' : 'info')">
                {{ row.loaded ? '已加载' : (row.enabled ? '加载失败' : '未加载') }}
              </el-tag>
            </template>
          </el-table-column>
          <el-table-column label="来源" width="80">
            <template #default="{ row }">{{ row.builtin ? '随包' : '安装' }}</template>
          </el-table-column>
          <!-- 红标：仓库里有比设备上更新的版本。只做提示，更新动作在插件中心部署 -->
          <el-table-column label="仓库" width="150">
            <template #default="{ row }">
              <el-tag v-if="updateOf(row.id)" class="plg-update" type="danger" size="small" effect="dark">
                可更新 {{ updateOf(row.id) }}
              </el-tag>
              <span v-else-if="repoLoaded" class="plg-hint">已是最新</span>
              <span v-else class="plg-hint">—</span>
            </template>
          </el-table-column>
          <el-table-column label="默认加载" width="96">
            <template #default="{ row }">
              <el-switch :model-value="row.enabled" size="small" :disabled="!canWrite"
                         @change="(v) => setEnabled(row, v)" />
            </template>
          </el-table-column>
          <el-table-column label="操作" width="270" fixed="right">
            <template #default="{ row }">
              <el-button link size="small" type="primary" :disabled="!canWrite || row.loaded"
                         @click="action(row, 'plugin_load', '加载')">加载</el-button>
              <el-button link size="small" :disabled="!canWrite || !row.loaded"
                         @click="action(row, 'plugin_unload', '卸载')">卸载</el-button>
              <el-button link size="small" :disabled="!canWrite || !row.loaded"
                         @click="action(row, 'plugin_reload', '重载')">重载</el-button>
              <el-button link size="small" :disabled="!row.has_doc" @click="openDoc(row)">文档</el-button>
              <el-button link size="small" type="danger" :disabled="!canWrite || row.builtin"
                         @click="remove(row)">删除</el-button>
            </template>
          </el-table-column>
          <template #empty><el-empty description="还没有插件" :image-size="46" /></template>
        </el-table>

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
              <el-button link size="small" type="primary" :disabled="!canWrite || row.active"
                         @click="switchVersion(row)">切换</el-button>
              <el-button link size="small" type="danger" :disabled="!canWrite || row.active || row.builtin"
                         @click="removeVersion(row)">删除</el-button>
            </template>
          </el-table-column>
          <template #empty><el-empty description="没有版本信息（旧布局插件）" :image-size="42" /></template>
        </el-table>
      </el-collapse-item>
    </el-collapse>

    <el-drawer v-model="docOpen" :title="'插件文档 · ' + (docTitle || '')" size="640px">
      <MarkdownView v-if="docText" :source="docText" />
      <el-empty v-else description="该插件没有提供说明文档" :image-size="54" />
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, onMounted, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import PluginCards from '@/components/plugin/PluginCards.vue'

const props = defineProps({
  devid: { type: String, required: true },
  isLocal: { type: Boolean, default: false },
  plugin: { type: String, default: '' },
  // 页签被激活时重新拉一次：插件可能是在插件中心/别的会话里装的
  active: { type: Boolean, default: true },
  // 设备架构（relay 的 caps_arch），用来挑仓库里同架构的版本；空则取任意架构
  arch: { type: String, default: '' },
})
const emit = defineEmits(['plugin'])

const plugins = ref([])
const current = ref(props.plugin)
const cat = ref('')
const schema = ref(null)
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
// 本地页没有账号体系，插件只读：安装/开关/删除都由管理台做
const canWrite = computed(() => !props.isLocal && can('device.plugin.write'))

const selected = computed(() => plugins.value.find((p) => p.id === current.value) || null)
// schema 两种写法都支持：多分组用 nav，单页插件可以直接给顶层 cards。
const nav = computed(() => {
  const sc = schema.value
  if (!sc) return []
  if (Array.isArray(sc.nav)) return sc.nav
  if (Array.isArray(sc.cards)) return [{ id: 'main', label: sc.title || '界面', cards: sc.cards }]
  return []
})
const writeOps = computed(() => ((selected.value && selected.value.ops) || [])
  .filter((o) => o.write).map((o) => o.name))
const groupLabel = computed(() => {
  const g = nav.value.find((x) => x.id === cat.value)
  return g ? g.label : ''
})
const cards = computed(() => {
  const g = nav.value.find((x) => x.id === cat.value) || nav.value[0]
  return (g && Array.isArray(g.cards)) ? g.cards : []
})

// 版本比较：按数字段依次比，忽略 -rc/.post 之类后缀。仓库与设备上的版本号
// 都是 <major>.<minor>.<patch>，缺段按 0 处理。
function cmpVer(a, b) {
  const pa = String(a || '').split(/[^0-9]+/).filter(Boolean).map(Number)
  const pb = String(b || '').split(/[^0-9]+/).filter(Boolean).map(Number)
  const n = Math.max(pa.length, pb.length)
  for (let i = 0; i < n; i++) {
    const d = (pa[i] || 0) - (pb[i] || 0)
    if (d) return d
  }
  return 0
}

// 设备上这个插件当前生效的版本（安装版本优先，随包版本也要参与比较）
function activeVer(row) {
  return row.active_version || row.version || ''
}

// 仓库里同架构的最新版本；设备架构未知时不按架构过滤，避免漏报
function updateOf(id) {
  const row = plugins.value.find((p) => p.id === id)
  const latest = repoLatest.value[id]
  if (!row || !latest || !latest.version) return ''
  if (cmpVer(latest.version, activeVer(row)) <= 0) return ''
  return latest.version
}

const updateCount = computed(() => plugins.value.filter((p) => updateOf(p.id)).length)

function rowClassName({ row }) {
  return updateOf(row.id) ? 'plg-row-update' : ''
}

// 插件按功能顺序排：设备 → 诊断 → 服务 → 安全 → 网络 → 外设，其余按名字跟在后面。
// 后端按 id 排序（sysop-dev 会跑到最前面），页签顺序要按使用习惯来。
const PLUGIN_ORDER = ['sysop-host', 'sysop-proc', 'sysop-svc', 'sysop-sec', 'sysop-net', 'sysop-dev',
  'sysinfo-proc', 'sysinfo-net', 'sysinfo-storage']
function sortPlugins(items) {
  const rank = (id) => {
    const i = PLUGIN_ORDER.indexOf(id)
    return i < 0 ? PLUGIN_ORDER.length : i
  }
  return items.slice().sort((a, b) => rank(a.id) - rank(b.id) || String(a.id).localeCompare(String(b.id)))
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
        if (!best || cmpVer(v.version, best.version) > 0) best = v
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
  loading.value = true
  err.value = ''
  try {
    const r = await call('plugin_list')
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
    if (selected.value) await loadVersions()
  } catch (e) {
    err.value = e.message || String(e)
  } finally {
    loading.value = false
  }
}

async function loadSchema() {
  schema.value = null
  cat.value = ''
  if (!current.value) return
  const p = plugins.value.find((x) => x.id === current.value)
  if (!p || !p.has_ui) return
  schemaLoading.value = true
  try {
    const r = await call('plugin_schema', { id: current.value })
    if (!r || r.ok !== true) {
      err.value = (r && r.error) || '读取插件界面失败'
      return
    }
    schema.value = (r.data && r.data.schema) || {}
    const first = nav.value[0]
    cat.value = first ? first.id : ''
  } finally {
    schemaLoading.value = false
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
    await ElMessageBox.confirm('删除插件 ' + row.id + '？文件会从设备上移除。', '删除插件', { type: 'warning' })
  } catch (e) {
    return
  }
  await action(row, 'plugin_delete', '删除')
}

function fmtTime(ms) {
  if (!ms) return '—'
  const d = new Date(Number(ms))
  const p = (n) => String(n).padStart(2, '0')
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`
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

async function loadVersions() {
  if (!selected.value) return
  verLoading.value = true
  try {
    const r = await call('plugin_versions', { id: selected.value.id })
    if (r && r.ok && r.data) {
      const idx = plugins.value.findIndex((p) => p.id === selected.value.id)
      if (idx >= 0) {
        plugins.value[idx].versions = r.data.items || []
        plugins.value[idx].active_version = r.data.active_version || ''
        plugins.value[idx].previous_version = r.data.previous_version || ''
      }
    }
  } finally {
    verLoading.value = false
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
  docTitle.value = row.name || row.id
  docText.value = ''
  docOpen.value = true
  const r = await call('plugin_doc', { id: row.id })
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

// 只有用户点页签才写 URL；程序化选默认插件（含深链纠正）不产生历史记录
function onPick(id) {
  emit('plugin', id || '')
}

watch(current, () => {
  loadSchema()
})
watch(() => props.active, (on) => { if (on) { loadList(); loadRepo() } })
// 设备详情页在同一个组件里切设备时 arch 会变；仓库最新版是按架构挑的，
// 不跟着重算就会出现「armv7l 设备看不到 x86 那份新版本」的漏报。
watch([() => props.devid, () => props.arch], () => { if (props.active) loadRepo() })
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
.plg-tab { display: inline-flex; align-items: center; gap: 6px; }
.plg-meta { display: flex; align-items: center; gap: 8px; }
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
.plg-update-tip { margin-bottom: 10px; }
.plg-schema { padding: 8px 2px; }
/* 有新版本的行整行淡红底，配合「可更新」标签，扫一眼就能找到 */
:deep(.plg-row-update) td { background: var(--el-color-danger-light-9) !important; }
:deep(.plg-row-update:hover) td { background: var(--el-color-danger-light-8) !important; }
</style>

<template>
  <div class="repo-pane">
    <el-form inline size="small" class="plg-repo-bar" @submit.prevent>
      <el-form-item>
        <el-input v-model="q" placeholder="搜索名称/ID/标签/开发者" clearable class="repo-q"
                  @keyup.enter="onSearch" @clear="onSearch">
          <template #prefix><el-icon><Search /></el-icon></template>
        </el-input>
      </el-form-item>
      <el-form-item>
        <el-select v-model="ftype" placeholder="类型" clearable class="w140" @change="onFilter">
          <el-option v-for="t in enabledTypes()" :key="t.key" :label="t.name || t.key" :value="t.key" />
        </el-select>
      </el-form-item>
      <el-form-item>
        <el-select v-model="fcat" placeholder="功能分类" clearable class="w150" @change="onFilter">
          <el-option v-for="c in catOptions" :key="c.key" :label="c.name || c.key" :value="c.key" />
        </el-select>
      </el-form-item>
      <el-form-item>
        <el-input v-model="ftag" placeholder="标签" clearable class="w120" @keyup.enter="onSearch" @clear="onSearch" />
      </el-form-item>
      <el-form-item v-if="canManageStates">
        <el-select v-model="fstate" placeholder="状态" class="w120" @change="onFilter">
          <el-option label="已发布" value="published" />
          <el-option label="待审核" value="pending" />
          <el-option label="已驳回" value="rejected" />
          <el-option label="已下架" value="unlisted" />
          <el-option label="已废弃" value="deprecated" />
          <el-option label="全部" value="all" />
        </el-select>
      </el-form-item>
      <el-form-item>
        <el-select v-model="sort" class="w140" @change="onFilter">
          <el-option label="综合热度" value="hot" />
          <el-option label="评分最高" value="rating" />
          <el-option label="下载最多" value="downloads" />
          <el-option label="安装最多" value="installs" />
          <el-option label="最新发布" value="new" />
          <el-option label="最近更新" value="updated" />
        </el-select>
      </el-form-item>
      <el-form-item>
        <el-button :loading="loading" @click="load">刷新</el-button>
      </el-form-item>
      <el-form-item v-if="selectable && sel.length">
        <span class="muted">已选 {{ sel.length }} 个</span>
        <el-button type="primary" :disabled="!canWrite" @click="$emit('batch')">批量部署…</el-button>
      </el-form-item>
      <el-form-item v-else>
        <span class="muted">共 {{ total }} 个插件</span>
      </el-form-item>
    </el-form>

    <AsyncState v-if="!loading && !rows.length" :empty="true" :empty-text="emptyText" />
    <template v-else>
      <el-table ref="tableRef" :data="rows" v-loading="loading" row-key="id" class="plg-table"
                @selection-change="onSelection">
        <el-table-column v-if="selectable && !isPhone" type="selection" width="44" />
        <el-table-column label="插件" :min-width="isPhone ? 0 : 200" show-overflow-tooltip>
          <template #default="{ row }">
            <div class="plg-name">
              <el-link type="primary" :underline="false" @click="$emit('detail', row)">{{ row.name }}</el-link>
              <el-tag v-if="badgeOf(row, 'verified')" size="small" type="success" effect="plain">已认证</el-tag>
              <el-tag v-if="badgeOf(row, 'official')" size="small" effect="plain">官方</el-tag>
              <el-tag v-if="badgeOf(row, 'featured')" size="small" type="warning" effect="plain">推荐</el-tag>
            </div>
            <div class="plg-id mono">{{ row.id }}</div>
            <div class="plg-tags">
              <el-tag v-for="t in (row.tags || []).slice(0, 4)" :key="t" size="small" effect="plain">{{ t }}</el-tag>
            </div>
            <div v-if="isPhone" class="plg-cell-sub">
              <div class="plg-cell-line">
                <el-tag size="small" effect="plain">{{ latestVer(row)?.version || row.latest_version || '—' }}</el-tag>
                <span class="muted">{{ row.publisher?.name || row.publisher?.devkey || '—' }}</span>
                <el-tag v-if="row.state && row.state !== 'published'" size="small" :type="stateType(row.state)">
                  {{ stateLabel(row.state) }}
                </el-tag>
              </div>
              <div class="plg-cell-line">
                <span class="muted">下载 {{ row.stats?.download_count || 0 }}</span>
                <span class="muted">安装 {{ row.stats?.install_count || 0 }}</span>
                <span class="muted">评分 {{ Number(row.stats?.rating_avg || 0).toFixed(1) }} ({{ row.stats?.rating_count || 0 }})</span>
                <span class="muted">{{ fmtTime(row.updated_ms) }}</span>
              </div>
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="类型/分类" width="104">
          <template #default="{ row }">
            <div>{{ typeName(row.type) }}</div>
            <div class="muted small">{{ categoryName(row.category) }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="开发者" width="108">
          <template #default="{ row }">
            <span>{{ row.publisher?.name || row.publisher?.devkey || '—' }}</span>
            <div v-if="row.publisher?.devkey" class="muted small mono">{{ row.publisher.devkey }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="评分" width="108">
          <template #default="{ row }">
            <el-rate :model-value="Number(row.stats?.rating_avg || 0)" disabled allow-half size="small" />
            <span class="muted small">{{ Number(row.stats?.rating_avg || 0).toFixed(1) }} ({{ row.stats?.rating_count || 0 }})</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="下载 / 安装" width="96">
          <template #default="{ row }">
            <span>{{ row.stats?.download_count || 0 }} / {{ row.stats?.install_count || 0 }}</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="版本" width="98">
          <template #default="{ row }">
            <el-tag size="small" effect="plain">{{ latestVer(row)?.version || row.latest_version || '—' }}</el-tag>
            <span v-if="row.state && row.state !== 'published'" class="state-tag">
              <el-tag size="small" :type="stateType(row.state)">{{ stateLabel(row.state) }}</el-tag>
            </span>
          </template>
        </el-table-column>
        <el-table-column v-if="kind === 'relay' && !isPhone" label="当前 Relay" width="132">
          <template #default="{ row }">
            <el-tag size="small" effect="plain" :type="relayStatus(row).type">{{ relayStatus(row).label }}</el-tag>
            <div v-if="relayLocal(row)" class="muted small mono">{{ relayLocal(row).active_version || relayLocal(row).version }}</div>
            <router-link v-if="relayLocal(row)" class="plg-link small" :to="relayLink(row)">打开本机功能</router-link>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="更新时间" width="118">
          <template #default="{ row }">{{ fmtTime(row.updated_ms || latestVer(row)?.mtime_ms) }}</template>
        </el-table-column>
        <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : (kind === 'relay' ? 196 : (kind === 'client' ? 188 : 176))">
          <template #default="{ row }">
            <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onAction(c, row)">
              <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
              <template #dropdown>
                <el-dropdown-menu>
                  <el-dropdown-item command="detail">详情</el-dropdown-item>
                  <el-dropdown-item v-if="kind === 'relay' && relayLocal(row)" command="relay">打开本机功能</el-dropdown-item>
                  <el-dropdown-item v-if="kind === 'agent'" command="deploy" :disabled="!canWrite">部署…</el-dropdown-item>
                  <el-dropdown-item v-if="kind === 'relay'" command="install" :disabled="!canWrite">安装到本 relay…</el-dropdown-item>
                  <el-dropdown-item v-if="kind === 'client'" command="copy">复制安装命令</el-dropdown-item>
                  <el-dropdown-item command="download">下载最新版</el-dropdown-item>
                </el-dropdown-menu>
              </template>
            </el-dropdown>
            <template v-else>
              <el-button link type="primary" size="small" @click="$emit('detail', row)">详情</el-button>
              <el-button v-if="kind === 'agent'" link type="primary" size="small" :disabled="!canWrite || !isPublished(row)"
                         @click="$emit('deploy', row, latestVer(row))">部署…</el-button>
              <el-button v-if="kind === 'relay'" link type="primary" size="small"
                         :disabled="!canWrite || !isPublished(row)"
                         @click="$emit('install-relay', row, latestVer(row))">安装到本 relay…</el-button>
              <el-button v-if="kind === 'client'" link type="primary" size="small" :disabled="!isPublished(row)"
                         @click="$emit('copy-cmd', row, latestVer(row))">复制安装命令</el-button>
              <el-button link type="primary" size="small" :disabled="!isPublished(row)"
                         @click="$emit('download', row, latestVer(row))">下载</el-button>
            </template>
          </template>
        </el-table-column>
        <template #empty><el-empty :description="emptyText" :image-size="54" /></template>
      </el-table>

      <div class="list-pager">
        <el-pagination v-model:current-page="page" :page-size="per" :total="total"
                       layout="prev, pager, next, total" background @current-change="load" />
      </div>
    </template>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref, watch } from 'vue'
import { Search, ArrowDown } from '@element-plus/icons-vue'
import { Api } from '@/shared/api.js'
import { bytesIec as bytes, timeShort as fmtTime } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { useRouter } from 'vue-router'
import { can } from '@/shared/store.js'
import { relayPluginStatus } from '@/shared/plugin-actions.js'
import {
  enabledCategories, enabledTypes, loadTaxonomy, taxonomy, typeName, categoryName,
} from '@/shared/plugin-taxonomy.js'
import AsyncState from '@/components/AsyncState.vue'

const emit = defineEmits(['detail', 'deploy', 'install-relay', 'download', 'copy-cmd', 'batch', 'selection-change'])
const props = defineProps({
  kind: { type: String, required: true },
  canWrite: { type: Boolean, default: false },
  selectable: { type: Boolean, default: false },
  relayState: { type: Object, default: () => ({}) },
  relayLoading: { type: Boolean, default: false },
  relayError: { type: String, default: '' },
  revisions: { type: Number, default: 0 },
})
const router = useRouter()
const { isPhone } = useBreakpoint()
const canManageStates = computed(() =>
  can('plugin.write') || can('plugin.review') || can('plugin.publish'))

const rows = ref([])
const total = ref(0)
const loading = ref(false)
const page = ref(1)
const per = 20
const q = ref('')
const ftype = ref('')
const fcat = ref('')
const ftag = ref('')
const fstate = ref('published')
const sort = ref('hot')
const sel = ref([])
const tableRef = ref(null)
const loads = reactive({ seq: 0 })

const catOptions = computed(() => enabledCategories(ftype.value))
const emptyText = computed(() => (q.value ? '没有匹配的插件' : '还没有插件'))

function latestVer(row) {
  return (row && row.versions && row.versions[0]) || null
}
function isPublished(row) {
  return !row.state || row.state === 'published' || row.state === 'deprecated'
}
function badgeOf(row, key) {
  return Array.isArray(row.badges) && row.badges.includes(key)
}
function stateLabel(s) {
  return { pending: '待审核', rejected: '已驳回', unlisted: '已下架', deprecated: '已废弃', published: '已发布' }[s] || s
}
function stateType(s) {
  if (s === 'pending') return 'warning'
  if (s === 'rejected') return 'danger'
  if (s === 'unlisted' || s === 'deprecated') return 'info'
  return 'success'
}
function relayLocal(row) {
  return Object.hasOwn(props.relayState, row.id) ? props.relayState[row.id] : null
}
function relayStatus(row) {
  if (props.relayError) return { label: '状态读取失败', type: 'warning' }
  if (props.relayLoading && !relayLocal(row)) return { label: '读取中', type: 'info' }
  return relayPluginStatus(relayLocal(row))
}
function relayLink(row) {
  return { path: '/relay-plugins', query: { plugin: row.id } }
}

async function load() {
  const seq = ++loads.seq
  loading.value = true
  try {
    const params = new URLSearchParams()
    params.set('kind', props.kind)
    params.set('page', String(page.value))
    params.set('page_size', String(per))
    if (q.value.trim()) params.set('q', q.value.trim())
    if (ftype.value) params.set('type', ftype.value)
    if (fcat.value) params.set('category', fcat.value)
    if (ftag.value.trim()) params.set('tag', ftag.value.trim())
    if (sort.value) params.set('sort', sort.value)
    if (fstate.value) params.set('state', fstate.value)
    const r = await Api.get('/api/v1/plugins?' + params.toString())
    if (seq !== loads.seq) return
    rows.value = (r && r.items) || []
    total.value = (r && r.total) || rows.value.length
    if (r && r.page && r.page !== page.value) page.value = r.page
  } catch (e) {
    if (seq === loads.seq) {
      rows.value = []
      total.value = 0
    }
  } finally {
    if (seq === loads.seq) loading.value = false
  }
}

function onSearch() {
  page.value = 1
  load()
}
function onFilter() {
  if (ftype.value && fcat.value) {
    const cat = taxonomy.categories.find((c) => c.key === fcat.value)
    if (cat && cat.type_key !== ftype.value) fcat.value = ''
  }
  page.value = 1
  load()
}
function onSelection(v) {
  sel.value = v || []
  emit('selection-change', sel.value)
}
function onAction(cmd, row) {
  const v = latestVer(row)
  if (cmd === 'detail') emit('detail', row)
  else if (cmd === 'relay') router.push(relayLink(row))
  else if (cmd === 'deploy') emit('deploy', row, v)
  else if (cmd === 'install') emit('install-relay', row, v)
  else if (cmd === 'copy') emit('copy-cmd', row, v)
  else if (cmd === 'download') emit('download', row, v)
}
function clearSelection() {
  sel.value = []
  if (tableRef.value) tableRef.value.clearSelection()
}

watch(() => props.kind, () => {
  q.value = ''
  ftype.value = ''
  fcat.value = ''
  ftag.value = ''
  fstate.value = 'published'
  sort.value = 'hot'
  page.value = 1
  clearSelection()
  load()
})
watch(() => props.revisions, () => { load() })
watch(() => fstate.value, () => {})

onMounted(async () => {
  loadTaxonomy()
  await load()
})

defineExpose({ reload: load, clearSelection, latestVer })
</script>

<style scoped>
.repo-pane { min-width: 0; }
.plg-repo-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 10px; flex-wrap: wrap; padding: 10px 12px 2px; border: 1px solid var(--el-border-color-lighter); border-radius: 10px; background: var(--el-fill-color-light); }
.plg-repo-bar :deep(.el-form-item) { margin-bottom: 8px; margin-right: 8px; }
.repo-q { width: 240px; }
.w120 { width: 120px; }
.w140 { width: 140px; }
.w150 { width: 150px; }
.plg-table { width: 100%; }
.plg-table { width: 100%; }
.plg-name { font-weight: 500; display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.plg-id { font-size: 12px; color: var(--el-text-color-secondary); }
.plg-link { color: var(--el-color-primary); }
.plg-tags { margin-top: 4px; display: flex; gap: 4px; flex-wrap: wrap; }
.mono { font-family: var(--el-font-family-mono, monospace); }
.small { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); }
.state-tag { margin-left: 6px; }
.plg-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 4px; }
.plg-cell-line { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; font-size: 12px; }
@media (max-width: 599px) {
  .repo-q { width: 100%; }
}
</style>
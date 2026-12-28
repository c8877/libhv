<template>
  <div class="disc-pane">
    <div v-if="featured.length" class="disc-feat">
      <div class="disc-sec-title">
        <span>发现精选</span>
        <span class="muted small">运营推荐优先，不足由榜单算法补位</span>
      </div>
      <div class="disc-cards" :class="{ 'is-many': featured.length > 3 }">
        <el-card v-for="p in featured" :key="p.kind + '/' + p.id" shadow="hover" class="disc-card"
                 @click="$emit('detail', p)">
          <div class="disc-card-head">
            <el-link type="primary" :underline="false" @click.stop="$emit('detail', p)">{{ p.name }}</el-link>
            <el-tag v-if="badgeOf(p, 'verified')" size="small" type="success" effect="plain">已认证</el-tag>
            <el-tag v-if="badgeOf(p, 'official')" size="small" effect="plain">官方</el-tag>
            <el-tag v-if="p.reason" size="small" effect="plain" :type="p.source === 'manual' ? 'warning' : 'info'">
              {{ p.source === 'manual' ? '运营推荐' : p.reason }}
            </el-tag>
          </div>
          <div class="disc-card-desc muted">{{ p.description || '—' }}</div>
          <div class="disc-card-meta">
            <div class="disc-card-row">
              <el-rate :model-value="Number(p.stats?.rating_avg || 0)" disabled allow-half size="small" />
              <span class="muted small">{{ Number(p.stats?.rating_avg || 0).toFixed(1) }} ({{ p.stats?.rating_count || 0 }})</span>
            </div>
            <div class="disc-card-row">
              <span class="muted small">下载 {{ p.stats?.download_count || 0 }} · 安装 {{ p.stats?.install_count || 0 }}</span>
            </div>
            <div v-if="p.tags?.length" class="disc-card-tags">
              <el-tag v-for="t in (p.tags || []).slice(0, 4)" :key="t" size="small" effect="plain">{{ t }}</el-tag>
            </div>
          </div>
          <div class="disc-card-foot">
            <span class="muted small">{{ p.publisher?.name || p.publisher?.devkey || '—' }}</span>
            <span class="muted small">{{ typeName(p.type) }} · {{ categoryName(p.category) }}</span>
          </div>
        </el-card>
      </div>
    </div>

    <div class="disc-sec-head">
      <div class="disc-sec-title">
        <span>插件榜单</span>
        <el-segmented v-model="dim" :options="DIMS" size="small" @change="onFilter" />
      </div>
    </div>

    <el-form inline size="small" class="disc-bar" @submit.prevent>
      <el-form-item>
        <el-input v-model="q" placeholder="搜索名称/ID/标签" clearable class="w200"
                  @keyup.enter="onFilter" @clear="onFilter">
          <template #prefix><el-icon><Search /></el-icon></template>
        </el-input>
      </el-form-item>
      <el-form-item>
        <el-select v-model="ftype" placeholder="类型" clearable class="w130" @change="onType">
          <el-option v-for="t in enabledTypes()" :key="t.key" :label="t.name || t.key" :value="t.key" />
        </el-select>
      </el-form-item>
      <el-form-item>
        <el-select v-model="fcat" placeholder="功能分类" clearable class="w140" @change="onFilter">
          <el-option v-for="c in catOptions" :key="c.key" :label="c.name || c.key" :value="c.key" />
        </el-select>
      </el-form-item>
      <el-form-item>
        <el-input v-model="ftag" placeholder="标签" clearable class="w110" @keyup.enter="onFilter" @clear="onFilter" />
      </el-form-item>
      <el-form-item>
        <el-segmented v-model="window" :options="WINDOWS" size="small" @change="onFilter" />
      </el-form-item>
      <el-form-item class="disc-bar-total">
        <span class="muted small">共 {{ total }} 个</span>
      </el-form-item>
    </el-form>

    <AsyncState v-if="!loading && !rows.length" :empty="true" empty-text="没有符合条件的插件" />
    <template v-else>
      <el-table :data="rows" v-loading="loading" size="small" class="disc-table">
        <el-table-column label="排名" width="64">
          <template #default="{ row }"><span class="mono rank">{{ row.rank }}</span></template>
        </el-table-column>
        <el-table-column label="插件" :min-width="isPhone ? 0 : 220">
          <template #default="{ row }">
            <div class="disc-name">
              <el-link type="primary" :underline="false" @click="$emit('detail', row)">{{ row.name }}</el-link>
              <el-tag v-if="badgeOf(row, 'verified')" size="small" type="success" effect="plain">已认证</el-tag>
              <el-tag v-if="badgeOf(row, 'official')" size="small" effect="plain">官方</el-tag>
              <el-tag v-if="row.state === 'deprecated'" size="small" type="info">已废弃</el-tag>
            </div>
            <div class="muted small mono">{{ row.id }}</div>
            <div class="disc-tags">
              <el-tag v-for="t in (row.tags || []).slice(0, 3)" :key="t" size="small" effect="plain">{{ t }}</el-tag>
            </div>
            <div v-if="isPhone" class="disc-row-meta muted small">
              <span>{{ typeName(row.type) }} · {{ categoryName(row.category) }}</span>
              <span>评分 {{ Number(row.stats?.rating_avg || 0).toFixed(1) }} ({{ row.stats?.rating_count || 0 }})</span>
              <span>下载 {{ row.stats?.download_count || 0 }} · 安装 {{ row.stats?.install_count || 0 }}</span>
              <span>版本 {{ row.latest_version || '—' }} · {{ fmtTime(row.updated_ms) }}</span>
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="类型/分类" width="130">
          <template #default="{ row }">
            <div>{{ typeName(row.type) }}</div>
            <div class="muted small">{{ categoryName(row.category) }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="开发者" width="120">
          <template #default="{ row }">{{ row.publisher?.name || row.publisher?.devkey || '—' }}</template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="评分" width="150">
          <template #default="{ row }">
            <el-rate :model-value="Number(row.stats?.rating_avg || 0)" disabled allow-half size="small" />
            <span class="muted small">{{ Number(row.stats?.rating_avg || 0).toFixed(1) }} ({{ row.stats?.rating_count || 0 }})</span>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="下载" width="80">
          <template #default="{ row }">{{ row.stats?.download_count || 0 }}</template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="安装" width="80">
          <template #default="{ row }">{{ row.stats?.install_count || 0 }}</template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="版本" width="100">
          <template #default="{ row }"><span class="mono">{{ row.latest_version || '—' }}</span></template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="更新时间" width="140">
          <template #default="{ row }">{{ fmtTime(row.updated_ms) }}</template>
        </el-table-column>
        <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 76 : 88">
          <template #default="{ row }">
            <el-button link type="primary" size="small" @click="$emit('detail', row)">详情</el-button>
          </template>
        </el-table-column>
      </el-table>
      <div class="list-pager">
        <el-pagination v-model:current-page="page" :page-size="per" :total="total"
                       layout="prev, pager, next, total" background @current-change="loadRank" />
      </div>
    </template>
  </div>
</template>

<script setup>
import { computed, onMounted, ref, watch } from 'vue'
import { Search } from '@element-plus/icons-vue'
import { Api } from '@/shared/api.js'
import { timeShort as fmtTime } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import {
  enabledCategories, enabledTypes, loadTaxonomy, taxonomy, typeName, categoryName,
} from '@/shared/plugin-taxonomy.js'
import AsyncState from '@/components/AsyncState.vue'

const emit = defineEmits(['detail'])
const props = defineProps({
  kind: { type: String, required: true },
  revisions: { type: Number, default: 0 },
})
const { isPhone } = useBreakpoint()
const DIMS = [
  { label: '综合', value: 'hot' },
  { label: '评分', value: 'rating' },
  { label: '下载', value: 'downloads' },
  { label: '安装', value: 'installs' },
  { label: '最新', value: 'new' },
  { label: '趋势', value: 'trending' },
]
const WINDOWS = [
  { label: '7 天', value: '7d' },
  { label: '30 天', value: '30d' },
  { label: '全部', value: 'all' },
]
const featured = ref([])
const rows = ref([])
const total = ref(0)
const loading = ref(false)
const page = ref(1)
const per = 20
const dim = ref('hot')
const window = ref('7d')
const q = ref('')
const ftype = ref('')
const fcat = ref('')
const ftag = ref('')
const catOptions = computed(() => enabledCategories(ftype.value))
let seq = 0

function badgeOf(p, key) {
  return Array.isArray(p.badges) && p.badges.includes(key)
}

async function loadFeatured() {
  try {
    const r = await Api.get('/api/v1/plugins/recommended?slot=featured&kind=' +
      encodeURIComponent(props.kind) + '&limit=6')
    featured.value = (r && r.items) || []
  } catch (e) {
    featured.value = []
  }
}

async function loadRank() {
  const my = ++seq
  loading.value = true
  try {
    const p = new URLSearchParams()
    p.set('kind', props.kind)
    p.set('dimension', dim.value)
    p.set('window', window.value)
    p.set('page', String(page.value))
    p.set('page_size', String(per))
    if (q.value.trim()) p.set('q', q.value.trim())
    if (ftype.value) p.set('type', ftype.value)
    if (fcat.value) p.set('category', fcat.value)
    if (ftag.value.trim()) p.set('tag', ftag.value.trim())
    const r = await Api.get('/api/v1/plugins/rankings?' + p.toString())
    if (my !== seq) return
    rows.value = (r && r.items) || []
    total.value = (r && r.total) || rows.value.length
  } catch (e) {
    if (my === seq) {
      rows.value = []
      total.value = 0
    }
  } finally {
    if (my === seq) loading.value = false
  }
}

function onFilter() {
  page.value = 1
  loadRank()
}
function onType() {
  if (ftype.value && fcat.value) {
    const c = taxonomy.categories.find((x) => x.key === fcat.value)
    if (c && c.type_key !== ftype.value) fcat.value = ''
  }
  onFilter()
}

watch(() => props.kind, () => {
  q.value = ''
  ftype.value = ''
  fcat.value = ''
  ftag.value = ''
  page.value = 1
  loadFeatured()
  loadRank()
})
watch(() => props.revisions, () => {
  loadFeatured()
  loadRank()
})

onMounted(async () => {
  loadTaxonomy()
  await Promise.all([loadFeatured(), loadRank()])
})

defineExpose({ reload: () => Promise.all([loadFeatured(), loadRank()]) })
</script>

<style scoped>
.disc-pane { min-width: 0; }
.disc-sec-title { display: flex; align-items: center; gap: 10px; margin: 0; font-weight: 600; flex-wrap: wrap; }
.disc-sec-head { display: flex; align-items: center; justify-content: space-between; gap: 10px; flex-wrap: wrap; margin: 8px 0 10px; }
.disc-feat { margin-bottom: 18px; }
.disc-feat > .disc-sec-title { margin-bottom: 10px; }
.disc-cards { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(100%, 255px), 1fr)); gap: 12px; }
.disc-cards.is-many { grid-template-columns: repeat(auto-fit, minmax(min(100%, 240px), 1fr)); }
.disc-card { cursor: pointer; min-width: 0; transition: border-color .18s, box-shadow .18s, transform .18s; }
.disc-card:hover { border-color: color-mix(in srgb, var(--el-color-primary) 34%, var(--el-border-color)); }
.disc-card :deep(.el-card__body) { padding: 14px; display: flex; flex-direction: column; gap: 8px; height: 100%; }
.disc-card-head { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; min-height: 24px; }
.disc-card-head .el-link { font-weight: 650; }
.disc-card-desc { font-size: 12.5px; line-height: 1.55; min-height: 38px; display: -webkit-box; -webkit-line-clamp: 2; -webkit-box-orient: vertical; overflow: hidden; }
.disc-card-meta { display: flex; flex-direction: column; gap: 6px; margin-top: auto; }
.disc-card-row { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.disc-card-tags { display: flex; gap: 4px; flex-wrap: wrap; }
.disc-card-foot { display: flex; justify-content: space-between; gap: 6px; flex-wrap: wrap; padding-top: 4px; border-top: 1px solid var(--el-border-color-lighter); }
.disc-bar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; padding: 10px 12px 2px; border: 1px solid var(--el-border-color-lighter); border-radius: 10px; background: var(--el-fill-color-light); }
.disc-bar :deep(.el-form-item) { margin-bottom: 8px; margin-right: 8px; }
.w110 { width: 110px; }
.w130 { width: 130px; }
.w140 { width: 140px; }
.w200 { width: 200px; }
.disc-table { width: 100%; }
.disc-name { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; font-weight: 500; }
.disc-tags { margin-top: 3px; display: flex; gap: 4px; flex-wrap: wrap; }
.rank { font-weight: 600; color: var(--el-color-primary); }
.mono { font-family: var(--el-font-family-mono, monospace); }
.small { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); }
</style>
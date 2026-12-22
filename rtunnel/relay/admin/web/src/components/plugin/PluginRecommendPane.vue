<template>
  <div class="rec-pane">
    <el-tabs v-model="tab">
      <el-tab-pane label="推荐位" name="slots">
        <el-form inline size="small" class="rec-bar" @submit.prevent>
          <el-form-item>
            <el-select v-model="fSlot" placeholder="全部推荐位" clearable class="w150" @change="loadRecs">
              <el-option v-for="s in SLOTS" :key="s.value" :label="s.label" :value="s.value" />
            </el-select>
          </el-form-item>
          <el-form-item>
            <el-select v-model="fKind" placeholder="全部类型" clearable class="w130" @change="loadRecs">
              <el-option label="Agent" value="agent" />
              <el-option label="Relay" value="relay" />
              <el-option label="Client" value="client" />
            </el-select>
          </el-form-item>
          <el-form-item>
            <el-button :loading="loading" @click="loadRecs">刷新</el-button>
          </el-form-item>
          <el-form-item>
            <el-button type="primary" @click="openAdd">添加推荐</el-button>
          </el-form-item>
          <el-form-item>
            <span class="muted">共 {{ recs.length }} 条，人工推荐优先，不足按补位算法补齐</span>
          </el-form-item>
        </el-form>

        <AsyncState v-if="!loading && !recs.length" :empty="true" empty-text="还没有人工推荐" />
        <template v-else>
          <el-table :data="pagedRecs" v-loading="loading" size="small" class="rec-table">
            <el-table-column label="推荐位" width="110">
              <template #default="{ row }">{{ slotLabel(row.slot) }}</template>
            </el-table-column>
            <el-table-column label="插件" min-width="180">
              <template #default="{ row }">
                <el-link type="primary" :underline="false" @click="$emit('detail', row)">
                  {{ row.kind }}/{{ row.plugin_id }}
                </el-link>
                <div v-if="isPhone" class="muted small">
                  排序 {{ row.sort }} · {{ windowText(row) }}
                </div>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="排序" width="80">
              <template #default="{ row }">{{ row.sort }}</template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="生效时间窗" width="210">
              <template #default="{ row }">{{ windowText(row) }}</template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="备注" min-width="140" show-overflow-tooltip>
              <template #default="{ row }">{{ row.remark || '—' }}</template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="添加时间" width="140">
              <template #default="{ row }">{{ fmtTime(row.created_ms) }}</template>
            </el-table-column>
            <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 76 : 130">
              <template #default="{ row }">
                <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onRecAction(c, row)">
                  <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                  <template #dropdown>
                    <el-dropdown-menu>
                      <el-dropdown-item command="edit">编辑…</el-dropdown-item>
                      <el-dropdown-item command="delete">删除</el-dropdown-item>
                    </el-dropdown-menu>
                  </template>
                </el-dropdown>
                <template v-else>
                  <el-button link type="primary" size="small" @click="openEdit(row)">编辑…</el-button>
                  <el-button link type="danger" size="small" @click="removeRec(row)">删除</el-button>
                </template>
              </template>
            </el-table-column>
            <template #empty><el-empty description="还没有人工推荐" :image-size="54" /></template>
          </el-table>
          <div class="list-pager">
            <el-pagination v-model:current-page="recPage" :page-size="recPer" :total="recs.length"
                           layout="prev, pager, next, total" background />
          </div>
        </template>
      </el-tab-pane>

      <el-tab-pane label="榜单权重与审核模式" name="config">
        <el-alert type="info" :closable="false" show-icon class="rec-alert"
                  title="综合热度 = 100 × Σ(权重 × 归一化指标) / Σ权重；修改后立即影响榜单与推荐补位" />
        <el-form ref="cfgFormRef" :model="cfg" label-width="130px" size="small" class="rec-form">
          <el-card shadow="never" class="rec-card">
            <template #header><span>热度权重（0-1）</span></template>
            <el-form-item label="7 日安装">
              <el-input-number v-model="cfg.weights.installs_7d" :min="0" :max="1" :step="0.05" :precision="2" />
            </el-form-item>
            <el-form-item label="30 日安装">
              <el-input-number v-model="cfg.weights.installs_30d" :min="0" :max="1" :step="0.05" :precision="2" />
            </el-form-item>
            <el-form-item label="7 日下载">
              <el-input-number v-model="cfg.weights.downloads_7d" :min="0" :max="1" :step="0.05" :precision="2" />
            </el-form-item>
            <el-form-item label="评分权重">
              <el-input-number v-model="cfg.weights.rating" :min="0" :max="1" :step="0.05" :precision="2" />
            </el-form-item>
            <el-form-item label="新鲜度权重">
              <el-input-number v-model="cfg.weights.freshness" :min="0" :max="1" :step="0.05" :precision="2" />
            </el-form-item>
            <el-form-item label="安装成功率权重">
              <el-input-number v-model="cfg.weights.success" :min="0" :max="1" :step="0.05" :precision="2" />
            </el-form-item>
            <el-form-item label="贝叶斯先验票数 c">
              <el-input-number v-model="cfg.weights.bayes_c" :min="0" :max="1000" :step="5" />
            </el-form-item>
            <el-form-item label="贝叶斯先验均分 m">
              <el-input-number v-model="cfg.weights.bayes_m" :min="0" :max="5" :step="0.1" :precision="1" />
            </el-form-item>
            <el-form-item label="新鲜度衰减天数">
              <el-input-number v-model="cfg.weights.freshness_days" :min="1" :max="3650" :step="1" />
            </el-form-item>
          </el-card>

          <el-card shadow="never" class="rec-card">
            <template #header><span>推荐位补位算法</span></template>
            <el-form-item v-for="f in FALLBACKS" :key="f.key" :label="f.label">
              <el-select v-model="cfg.fallback[f.key]" class="w160">
                <el-option v-for="d in DIMS" :key="d.value" :label="d.label" :value="d.value" />
              </el-select>
            </el-form-item>
            <el-form-item label="单次补位上限">
              <el-input-number v-model="cfg.fallback.limit_max" :min="1" :max="50" :step="1" />
            </el-form-item>
          </el-card>

          <el-card shadow="never" class="rec-card">
            <template #header><span>发布审核模式</span></template>
            <el-form-item label="审核模式">
              <el-radio-group v-model="cfg.review_mode">
                <el-radio value="always">全部审核（always）</el-radio>
                <el-radio value="trusted">可信开发者直发（trusted）</el-radio>
              </el-radio-group>
              <div class="muted small rec-tip">
                always：除具备 plugin.write / plugin.review 外，发布一律进入待审核；
                trusted：auto_publish 的开发者可直接发布，其余仍待审核。
              </div>
            </el-form-item>
          </el-card>

          <el-form-item>
            <el-button type="primary" :loading="saving" @click="saveCfg">保存配置</el-button>
            <el-button :loading="cfgLoading" @click="loadCfg">重新读取</el-button>
          </el-form-item>
        </el-form>
      </el-tab-pane>
    </el-tabs>

    <el-dialog v-model="dlg.open" :title="dlg.id ? '编辑推荐' : '添加推荐'"
               :width="isPhone ? '94%' : '560px'" :close-on-click-modal="false">
      <el-form ref="dlgFormRef" :model="dlg.form" :rules="dlgRules" label-width="92px" size="small">
        <template v-if="!dlg.id">
          <el-form-item label="推荐位" prop="slot">
            <el-select v-model="dlg.form.slot" class="w-full">
              <el-option v-for="s in SLOTS" :key="s.value" :label="s.label" :value="s.value" />
            </el-select>
          </el-form-item>
          <el-form-item label="插件类型" prop="kind">
            <el-select v-model="dlg.form.kind" class="w-full" @change="loadCandidates">
              <el-option label="Agent" value="agent" />
              <el-option label="Relay" value="relay" />
              <el-option label="Client" value="client" />
            </el-select>
          </el-form-item>
          <el-form-item label="插件" prop="plugin_id">
            <el-select v-model="dlg.form.plugin_id" filterable placeholder="选择已发布插件" class="w-full">
              <el-option v-for="c in candidates" :key="c.id" :label="(c.name || c.id) + ' (' + c.id + ')'"
                         :value="c.id" />
            </el-select>
          </el-form-item>
        </template>
        <el-form-item v-else label="插件">
          <span>{{ dlg.form.slotLabel }} · {{ dlg.form.kind }}/{{ dlg.form.plugin_id }}</span>
        </el-form-item>
        <el-form-item label="排序">
          <el-input-number v-model="dlg.form.sort" :min="0" :max="9999" :step="1" />
          <span class="muted small rec-tip-inline">数字越小越靠前</span>
        </el-form-item>
        <el-form-item label="开始时间">
          <el-date-picker v-model="dlg.form.start_ms" type="datetime" value-format="x"
                          placeholder="留空立即生效" clearable />
        </el-form-item>
        <el-form-item label="结束时间">
          <el-date-picker v-model="dlg.form.end_ms" type="datetime" value-format="x"
                          placeholder="留空长期有效" clearable />
        </el-form-item>
        <el-form-item label="备注">
          <el-input v-model="dlg.form.remark" placeholder="运营备注（可选）" maxlength="200" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="dlg.open = false">取消</el-button>
        <el-button type="primary" :loading="dlg.saving" @click="submitRec">保存</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { ArrowDown } from '@element-plus/icons-vue'
import { Api } from '@/shared/api.js'
import { timeShort as fmtTime } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { usePaged } from '@/shared/usePaged.js'
import AsyncState from '@/components/AsyncState.vue'

const emit = defineEmits(['detail'])
const { isPhone } = useBreakpoint()

const SLOTS = [
  { label: '精选推荐（featured）', value: 'featured' },
  { label: '横幅（banner）', value: 'banner' },
  { label: '分类置顶（kind_top）', value: 'kind_top' },
  { label: '功能置顶（category_top）', value: 'category_top' },
]
const DIMS = [
  { label: '综合热度', value: 'hot' },
  { label: '评分（贝叶斯）', value: 'rating' },
  { label: '下载量', value: 'downloads' },
  { label: '安装量', value: 'installs' },
  { label: '最新上架', value: 'new' },
  { label: '近期增长', value: 'trending' },
]
const FALLBACKS = [
  { key: 'featured', label: '精选推荐补位' },
  { key: 'banner', label: '横幅补位' },
  { key: 'kind_top', label: '分类置顶补位' },
  { key: 'category_top', label: '功能置顶补位' },
]
const tab = ref('slots')

function slotLabel(v) {
  const s = SLOTS.find((x) => x.value === v)
  return s ? s.label.replace(/（.*?）/, '') : v
}
function windowText(r) {
  const a = r.start_ms ? fmtTime(r.start_ms) : '立即'
  const b = r.end_ms ? fmtTime(r.end_ms) : '长期'
  return a + ' ~ ' + b
}

// ---- 推荐位 ----
const recs = ref([])
const loading = ref(false)
const fSlot = ref('')
const fKind = ref('')
const { page: recPage, per: recPer, rows: pagedRecs } = usePaged(recs, { per: 20, reset: [fSlot, fKind] })

async function loadRecs() {
  loading.value = true
  try {
    const p = new URLSearchParams()
    if (fSlot.value) p.set('slot', fSlot.value)
    if (fKind.value) p.set('kind', fKind.value)
    const r = await Api.get('/api/v1/plugins/recommendations' + (p.toString() ? '?' + p.toString() : ''))
    recs.value = (r && r.items) || []
  } catch (e) {
    recs.value = []
    ElMessage.error('读取推荐位失败：' + (e.message || e))
  } finally {
    loading.value = false
  }
}

const candidates = ref([])
async function loadCandidates() {
  try {
    const r = await Api.get('/api/v1/plugins?kind=' + encodeURIComponent(dlg.form.kind) +
      '&state=published&page_size=100')
    candidates.value = (r && r.items) || []
  } catch (e) {
    candidates.value = []
  }
}

const dlg = reactive({
  open: false, saving: false, id: 0,
  form: { slot: 'featured', kind: 'agent', plugin_id: '', sort: 0, start_ms: null, end_ms: null, remark: '', slotLabel: '' },
})
const dlgFormRef = ref(null)
const dlgRules = {
  slot: [{ required: true, message: '请选择推荐位', trigger: 'change' }],
  kind: [{ required: true, message: '请选择类型', trigger: 'change' }],
  plugin_id: [{ required: true, message: '请选择插件', trigger: 'change' }],
}
function openAdd() {
  dlg.id = 0
  dlg.form = { slot: fSlot.value || 'featured', kind: fKind.value || 'agent', plugin_id: '',
    sort: 0, start_ms: null, end_ms: null, remark: '', slotLabel: '' }
  dlg.open = true
  loadCandidates()
  if (dlgFormRef.value) dlgFormRef.value.clearValidate()
}
function openEdit(row) {
  dlg.id = row.id
  dlg.form = {
    slot: row.slot, kind: row.kind, plugin_id: row.plugin_id, sort: row.sort || 0,
    start_ms: row.start_ms || null, end_ms: row.end_ms || null, remark: row.remark || '',
    slotLabel: slotLabel(row.slot),
  }
  dlg.open = true
  if (dlgFormRef.value) dlgFormRef.value.clearValidate()
}
async function submitRec() {
  if (dlgFormRef.value) {
    try {
      await dlgFormRef.value.validate()
    } catch (e) {
      return
    }
  }
  dlg.saving = true
  try {
    const start_ms = Number(dlg.form.start_ms) || 0
    const end_ms = Number(dlg.form.end_ms) || 0
    if (dlg.id) {
      await Api.patch('/api/v1/plugins/recommendations/' + dlg.id,
        { sort: dlg.form.sort || 0, start_ms, end_ms, remark: dlg.form.remark || '' })
      ElMessage.success('已更新推荐')
    } else {
      await Api.post('/api/v1/plugins/recommendations', {
        slot: dlg.form.slot, kind: dlg.form.kind, plugin_id: dlg.form.plugin_id,
        sort: dlg.form.sort || 0, start_ms, end_ms, remark: dlg.form.remark || '',
      })
      ElMessage.success('已添加推荐')
    }
    dlg.open = false
    await loadRecs()
  } catch (e) {
    ElMessage.error('保存失败：' + (e.message || e))
  } finally {
    dlg.saving = false
  }
}
async function removeRec(row) {
  try {
    await ElMessageBox.confirm('删除推荐 ' + row.kind + '/' + row.plugin_id + '（' + slotLabel(row.slot) + '）？',
      '删除推荐', { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.del('/api/v1/plugins/recommendations/' + row.id)
    ElMessage.success('已删除')
    await loadRecs()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}
function onRecAction(cmd, row) {
  if (cmd === 'edit') openEdit(row)
  else if (cmd === 'delete') removeRec(row)
}

// ---- 榜单/审核配置 ----
const cfg = reactive({
  weights: { installs_7d: 0, installs_30d: 0, downloads_7d: 0, rating: 0, freshness: 0, success: 0,
    bayes_c: 0, bayes_m: 0, freshness_days: 0 },
  fallback: { featured: 'hot', banner: 'hot', kind_top: 'hot', category_top: 'hot', limit_max: 10 },
  review_mode: 'always',
})
const cfgLoading = ref(false)
const saving = ref(false)
const cfgFormRef = ref(null)

function applyCfg(r) {
  if (!r) return
  if (r.weights) Object.keys(cfg.weights).forEach((k) => {
    if (r.weights[k] !== undefined) cfg.weights[k] = Number(r.weights[k])
  })
  if (r.fallback) Object.keys(cfg.fallback).forEach((k) => {
    if (r.fallback[k] !== undefined) cfg.fallback[k] = r.fallback[k]
  })
  if (r.review_mode) cfg.review_mode = r.review_mode
}

async function loadCfg() {
  cfgLoading.value = true
  try {
    applyCfg(await Api.get('/api/v1/plugins/rank-config'))
  } catch (e) {
    ElMessage.error('读取配置失败：' + (e.message || e))
  } finally {
    cfgLoading.value = false
  }
}

async function saveCfg() {
  saving.value = true
  try {
    const body = {
      weights: { ...cfg.weights },
      fallback: { ...cfg.fallback },
      review_mode: cfg.review_mode,
    }
    applyCfg(await Api.patch('/api/v1/plugins/rank-config', body))
    ElMessage.success('配置已保存')
  } catch (e) {
    ElMessage.error('保存失败：' + (e.message || e))
  } finally {
    saving.value = false
  }
}

onMounted(() => {
  loadRecs()
  loadCfg()
})

defineExpose({ reload: () => Promise.all([loadRecs(), loadCfg()]) })
</script>

<style scoped>
.rec-pane { min-width: 0; }
.rec-bar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.rec-bar :deep(.el-form-item) { margin-bottom: 8px; margin-right: 8px; }
.w130 { width: 130px; }
.w150 { width: 150px; }
.w160 { width: 160px; }
.w-full { width: 100%; }
.rec-table { width: 100%; }
.rec-alert { margin-bottom: 10px; }
.rec-form { max-width: 720px; }
.rec-card { margin-bottom: 12px; }
.rec-card :deep(.el-card__header) { padding: 10px 14px; }
.rec-card :deep(.el-card__body) { padding: 14px 14px 2px; }
.rec-tip { margin-top: 4px; line-height: 1.5; }
.rec-tip-inline { margin-left: 8px; }
.small { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); }
@media (max-width: 599px) {
  .w130, .w150, .w160 { width: 100%; }
}
</style>

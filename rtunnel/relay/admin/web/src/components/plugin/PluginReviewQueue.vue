<template>
  <div class="rvq-pane">
    <el-form inline size="small" class="rvq-bar" @submit.prevent>
      <el-form-item>
        <el-select v-model="state" class="w130" @change="onFilter">
          <el-option label="待审核" value="pending" />
          <el-option label="已驳回" value="rejected" />
          <el-option label="已发布" value="published" />
          <el-option label="已下架" value="unlisted" />
          <el-option label="已废弃" value="deprecated" />
          <el-option label="全部状态" value="all" />
        </el-select>
      </el-form-item>
      <el-form-item>
        <el-select v-model="kind" placeholder="全部类型" clearable class="w130" @change="onFilter">
          <el-option label="Agent" value="agent" />
          <el-option label="Relay" value="relay" />
          <el-option label="Client" value="client" />
        </el-select>
      </el-form-item>
      <el-form-item v-if="canReview">
        <el-input v-model="publisher" placeholder="开发者 devkey" clearable class="w160"
                  @keyup.enter="onFilter" @clear="onFilter" />
      </el-form-item>
      <el-form-item>
        <el-button :loading="loading" @click="load">刷新</el-button>
      </el-form-item>
      <el-form-item v-if="canReview && sel.length">
        <span class="muted">已选 {{ sel.length }} 个</span>
        <el-button type="primary" :loading="batchBusy" @click="approveSelected">
          批量通过（{{ sel.length }}）
        </el-button>
      </el-form-item>
      <el-form-item v-else>
        <span class="muted">共 {{ total }} 条{{ canReview ? '' : '（仅显示我所属开发者的提交）' }}</span>
      </el-form-item>
    </el-form>

    <AsyncState v-if="!loading && !rows.length" :empty="true" :empty-text="emptyText" />
    <template v-else>
      <el-table ref="tableRef" :data="rows" v-loading="loading" size="small" class="rvq-table"
                row-key="rowKey" @selection-change="onSelection">
        <el-table-column v-if="canReview && !isPhone" type="selection" width="44" />
        <el-table-column label="插件" :min-width="isPhone ? 0 : 200">
          <template #default="{ row }">
            <div class="rvq-name">
              <el-link type="primary" :underline="false" @click="$emit('detail', row)">
                {{ row.name || row.plugin_id }}
              </el-link>
              <el-tag size="small" effect="plain" class="rvq-kind">{{ kindLabel(row.kind) }}</el-tag>
            </div>
            <div class="muted small mono">{{ row.plugin_id }}</div>
            <div class="rvq-tags">
              <el-tag v-for="t in (row.tags || []).slice(0, 3)" :key="t" size="small" effect="plain">{{ t }}</el-tag>
            </div>
            <div v-if="isPhone" class="rvq-cell-sub">
              <div class="rvq-line">
                <span class="mono">{{ row.version }}</span>
                <span class="muted mono">{{ row.arch }}</span>
                <el-tag size="small" :type="stateType(row.state)">{{ stateLabel(row.state) }}</el-tag>
              </div>
              <div class="rvq-line muted">
                {{ row.developer?.name || row.developer?.devkey || '—' }} ·
                {{ fmtTime(row.submitted_ms || row.reviewed_ms) }}
              </div>
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="版本 / 架构" width="108">
          <template #default="{ row }">
            <span class="mono">{{ row.version }}</span>
            <div class="muted small mono">{{ row.arch }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="开发者" width="108">
          <template #default="{ row }">
            <span>{{ row.developer?.name || row.developer?.devkey || '—' }}</span>
            <div v-if="row.developer?.devkey" class="muted small mono">{{ row.developer.devkey }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="提交" width="120">
          <template #default="{ row }">
            <div>{{ row.username || '—' }}</div>
            <div class="muted small">{{ fmtTime(row.submitted_ms) }}</div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="变更记录" min-width="160" show-overflow-tooltip>
          <template #default="{ row }">{{ row.changelog || '—' }}</template>
        </el-table-column>
        <el-table-column label="状态" :width="isPhone ? 92 : 110">
          <template #default="{ row }">
            <el-tag size="small" :type="stateType(row.state)">{{ stateLabel(row.state) }}</el-tag>
            <div v-if="row.state === 'rejected' && row.reject_reason" class="rvq-reject">
              {{ row.reject_reason }}
            </div>
          </template>
        </el-table-column>
        <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 76 : 176">
          <template #default="{ row }">
            <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onAction(c, row)">
              <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
              <template #dropdown>
                <el-dropdown-menu>
                  <el-dropdown-item command="preview">预览</el-dropdown-item>
                  <el-dropdown-item v-if="canReview && row.state === 'pending'" command="approve">通过</el-dropdown-item>
                  <el-dropdown-item v-if="canReview && row.state === 'pending'" command="reject">驳回…</el-dropdown-item>
                  <el-dropdown-item v-if="canReview && row.state === 'published'" command="unlist">下架</el-dropdown-item>
                  <el-dropdown-item v-if="canReview && row.state === 'published'" command="deprecate">废弃</el-dropdown-item>
                  <el-dropdown-item v-if="canReview && (row.state === 'unlisted' || row.state === 'deprecated')"
                                    command="republish">重新上架</el-dropdown-item>
                </el-dropdown-menu>
              </template>
            </el-dropdown>
            <template v-else>
              <el-button link type="primary" size="small" @click="openPreview(row)">预览</el-button>
              <template v-if="canReview && row.state === 'pending'">
                <el-button link type="success" size="small" :loading="busyKey === row.rowKey"
                           @click="approve(row)">通过</el-button>
                <el-button link type="danger" size="small" @click="openReject(row)">驳回…</el-button>
              </template>
              <el-button v-if="canReview && row.state === 'published'" link type="warning" size="small"
                         @click="setState(row, 'unlisted')">下架</el-button>
              <el-button v-if="canReview && (row.state === 'unlisted' || row.state === 'deprecated')"
                         link type="primary" size="small" @click="setState(row, 'published')">重新上架</el-button>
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

    <el-drawer v-model="pv.open" :title="'预览 ' + (pv.row?.name || pv.row?.plugin_id || '')"
               :size="isPhone ? '100%' : '680px'" destroy-on-close>
      <template v-if="pv.row">
        <el-descriptions :column="1" border size="small" class="rvq-desc">
          <el-descriptions-item label="插件">{{ pv.row.name }}（{{ pv.row.kind }}/{{ pv.row.plugin_id }}）</el-descriptions-item>
          <el-descriptions-item label="版本 / 架构">
            <span class="mono">{{ pv.row.version }}</span> · <span class="mono">{{ pv.row.arch }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="开发者">
            {{ pv.row.developer?.name || '—' }}
            <span v-if="pv.row.developer?.devkey" class="muted mono">（{{ pv.row.developer.devkey }}）</span>
          </el-descriptions-item>
          <el-descriptions-item label="类型 / 分类">
            {{ typeName(pv.row.type) }} / {{ categoryName(pv.row.category) }}
          </el-descriptions-item>
          <el-descriptions-item label="标签">
            <el-tag v-for="t in (pv.row.tags || [])" :key="t" size="small" effect="plain" class="rvq-tag">{{ t }}</el-tag>
            <span v-if="!(pv.row.tags || []).length" class="muted">—</span>
          </el-descriptions-item>
          <el-descriptions-item label="SHA-256">
            <span class="mono rvq-sha">{{ pv.row.sha256 || '—' }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="提交人 / 时间">
            {{ pv.row.username || '—' }} · {{ fmtTime(pv.row.submitted_ms) }}
          </el-descriptions-item>
          <el-descriptions-item v-if="pv.row.reviewed_ms" label="审核">
            {{ fmtTime(pv.row.reviewed_ms) }}
            <span v-if="pv.row.reject_reason" class="rvq-reject"> · {{ pv.row.reject_reason }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="变更记录">{{ pv.row.changelog || '—' }}</el-descriptions-item>
        </el-descriptions>
        <div class="rvq-doc-title">README</div>
        <MarkdownView v-if="pv.doc" :source="pv.doc" />
        <el-empty v-else description="该版本没有说明文档" :image-size="54" />
      </template>
    </el-drawer>

    <el-dialog v-model="rj.open" title="驳回发布" :width="isPhone ? '94%' : '520px'" :close-on-click-modal="false">
      <el-form ref="rjFormRef" :model="rj" :rules="rejectRules" label-width="72px" size="small">
        <el-form-item label="插件">
          <span>{{ rj.row?.name || rj.row?.plugin_id }} {{ rj.row?.version }} ({{ rj.row?.arch }})</span>
        </el-form-item>
        <el-form-item label="原因" prop="reason">
          <el-input v-model="rj.reason" type="textarea" :rows="4" maxlength="500" show-word-limit
                    placeholder="必填：告诉开发者哪里不符合发布标准（最多 500 字）" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="rj.open = false">取消</el-button>
        <el-button type="danger" :loading="rj.saving" @click="submitReject">驳回</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { ArrowDown } from '@element-plus/icons-vue'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { timeShort as fmtTime } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { loadTaxonomy, typeName, categoryName } from '@/shared/plugin-taxonomy.js'
import AsyncState from '@/components/AsyncState.vue'
import MarkdownView from '@/components/MarkdownView.vue'

const emit = defineEmits(['detail', 'changed'])
const props = defineProps({
  defaultState: { type: String, default: 'pending' },
  kind: { type: String, default: '' },
  revisions: { type: Number, default: 0 },
})
const { isPhone } = useBreakpoint()
const canReview = computed(() => can('plugin.review') || can('plugin.write'))

const rows = ref([])
const total = ref(0)
const page = ref(1)
const per = 20
const loading = ref(false)
const state = ref(props.defaultState || 'pending')
const kind = ref(props.kind || '')
const publisher = ref('')
const sel = ref([])
const tableRef = ref(null)
const busyKey = ref('')
const batchBusy = ref(false)
let seq = 0

const emptyText = computed(() => {
  if (state.value === 'pending') return canReview.value ? '没有待审核的版本' : '你没有待审核的提交'
  return '没有符合条件的版本'
})

function stateLabel(s) {
  return { pending: '待审核', rejected: '已驳回', published: '已发布', unlisted: '已下架',
    deprecated: '已废弃' }[s] || s
}
function stateType(s) {
  if (s === 'pending') return 'warning'
  if (s === 'rejected') return 'danger'
  if (s === 'unlisted' || s === 'deprecated') return 'info'
  return 'success'
}
function kindLabel(k) {
  return { agent: 'Agent', relay: 'Relay', client: 'Client' }[k] || k
}

async function load() {
  const my = ++seq
  loading.value = true
  try {
    const q = new URLSearchParams()
    q.set('state', state.value || 'pending')
    q.set('page', String(page.value))
    q.set('page_size', String(per))
    if (kind.value) q.set('kind', kind.value)
    if (canReview.value) {
      if (publisher.value.trim()) q.set('publisher', publisher.value.trim())
    } else {
      q.set('mine', '1')
    }
    const r = await Api.get('/api/v1/plugins/review/queue?' + q.toString())
    if (my !== seq) return
    rows.value = ((r && r.items) || []).map((x) => ({
      ...x,
      rowKey: [x.kind, x.plugin_id, x.version, x.arch].join('|'),
    }))
    total.value = (r && r.total) || rows.value.length
    if (r && r.page && r.page !== page.value) page.value = r.page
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
  clearSelection()
  load()
}
function onSelection(v) {
  sel.value = v || []
}
function clearSelection() {
  sel.value = []
  if (tableRef.value) tableRef.value.clearSelection()
}

async function approve(row) {
  busyKey.value = row.rowKey
  try {
    await Api.post('/api/v1/plugins/review/' + encodeURIComponent(row.kind) + '/' +
      encodeURIComponent(row.plugin_id) + '/' + encodeURIComponent(row.version) + '/approve',
    { arch: row.arch })
    ElMessage.success('已通过 ' + row.plugin_id + ' ' + row.version)
    await load()
    emit('changed')
  } catch (e) {
    ElMessage.error('通过失败：' + (e.message || e))
  } finally {
    busyKey.value = ''
  }
}

async function approveSelected() {
  const list = sel.value.filter((r) => r.state === 'pending')
  if (!list.length) {
    ElMessage.warning('没有可审核通过的待审核版本')
    return
  }
  try {
    await ElMessageBox.confirm('批量通过 ' + list.length + ' 个版本？', '批量通过', { type: 'warning' })
  } catch (e) {
    return
  }
  batchBusy.value = true
  let ok = 0
  const failed = []
  for (const row of list) {
    try {
      await Api.post('/api/v1/plugins/review/' + encodeURIComponent(row.kind) + '/' +
        encodeURIComponent(row.plugin_id) + '/' + encodeURIComponent(row.version) + '/approve',
      { arch: row.arch })
      ok++
    } catch (e) {
      failed.push(row.plugin_id + '@' + row.version)
    }
  }
  batchBusy.value = false
  if (failed.length) ElMessage.warning('通过 ' + ok + ' 个，失败 ' + failed.length + ' 个：' + failed.slice(0, 3).join('、'))
  else ElMessage.success('已通过 ' + ok + ' 个版本')
  clearSelection()
  await load()
  emit('changed')
}

const rj = reactive({ open: false, saving: false, reason: '', row: null })
const rjFormRef = ref(null)
const rejectRules = {
  reason: [
    { required: true, message: '必须填写驳回原因', trigger: 'blur' },
    { max: 500, message: '驳回原因最多 500 字', trigger: 'blur' },
  ],
}
function openReject(row) {
  rj.row = row
  rj.reason = ''
  rj.open = true
  if (rjFormRef.value) rjFormRef.value.clearValidate()
}
async function submitReject() {
  if (!rjFormRef.value) return
  try {
    await rjFormRef.value.validate()
  } catch (e) {
    return
  }
  if (!rj.row) return
  rj.saving = true
  try {
    await Api.post('/api/v1/plugins/review/' + encodeURIComponent(rj.row.kind) + '/' +
      encodeURIComponent(rj.row.plugin_id) + '/' + encodeURIComponent(rj.row.version) + '/reject',
    { arch: rj.row.arch, reason: rj.reason.trim() })
    ElMessage.success('已驳回 ' + rj.row.plugin_id + ' ' + rj.row.version)
    rj.open = false
    await load()
    emit('changed')
  } catch (e) {
    ElMessage.error('驳回失败：' + (e.message || e))
  } finally {
    rj.saving = false
  }
}

async function setState(row, next) {
  const label = stateLabel(next)
  try {
    await ElMessageBox.confirm('把 ' + row.plugin_id + ' ' + row.version + ' (' + row.arch + ') 设为「' + label + '」？',
      label, { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.post('/api/v1/plugins/' + encodeURIComponent(row.kind) + '/' +
      encodeURIComponent(row.plugin_id) + '/state',
    { state: next, version: row.version, arch: row.arch })
    ElMessage.success('已设为' + label)
    await load()
    emit('changed')
  } catch (e) {
    ElMessage.error('操作失败：' + (e.message || e))
  }
}

const pv = reactive({ open: false, row: null, doc: '' })
let pvSeq = 0
async function openPreview(row) {
  pv.row = row
  pv.doc = ''
  pv.open = true
  const my = ++pvSeq
  try {
    const r = await fetch('/api/v1/plugins/' + encodeURIComponent(row.kind) + '/' +
      encodeURIComponent(row.plugin_id) + '/doc?version=' + encodeURIComponent(row.version) +
      '&arch=' + encodeURIComponent(row.arch),
    { headers: { 'X-Requested-With': 'fetch' } })
    const text = r.ok ? await r.text() : ''
    if (my === pvSeq) pv.doc = text
  } catch (e) {
    if (my === pvSeq) pv.doc = ''
  }
}

function onAction(cmd, row) {
  if (cmd === 'preview') return openPreview(row)
  if (cmd === 'approve') return approve(row)
  if (cmd === 'reject') return openReject(row)
  if (cmd === 'unlist') return setState(row, 'unlisted')
  if (cmd === 'deprecate') return setState(row, 'deprecated')
  if (cmd === 'republish') return setState(row, 'published')
}

watch(() => props.defaultState, (v) => {
  if (v && v !== state.value) {
    state.value = v
    page.value = 1
    load()
  }
})
watch(() => props.kind, (v) => {
  kind.value = v || ''
  page.value = 1
  load()
})
watch(() => props.revisions, () => load())
watch(state, () => load())

onMounted(() => {
  loadTaxonomy()
  load()
})

defineExpose({ reload: load, clearSelection })
</script>

<style scoped>
.rvq-pane { min-width: 0; }
.rvq-bar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; padding: 10px 12px 2px; margin-bottom: 10px; border: 1px solid var(--el-border-color-lighter); border-radius: 10px; background: var(--el-fill-color-light); }
.rvq-bar :deep(.el-form-item) { margin-bottom: 8px; margin-right: 8px; }
.w130 { width: 130px; }
.w160 { width: 160px; }
.rvq-table { width: 100%; }
.rvq-table :deep(.el-table__inner-wrapper) { overflow-x: auto; }
.rvq-name { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; font-weight: 500; }
.rvq-kind { font-size: 11px; }
.rvq-tags { margin-top: 3px; display: flex; gap: 4px; flex-wrap: wrap; }
.rvq-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 2px; }
.rvq-line { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; font-size: 12px; }
.rvq-reject { margin-top: 3px; font-size: 12px; color: var(--el-color-danger); line-height: 1.4; }
.rvq-desc { margin-bottom: 12px; }
.rvq-tag { margin-right: 4px; }
.rvq-sha { font-size: 12px; word-break: break-all; }
.rvq-doc-title { font-weight: 500; margin: 4px 0 8px; }
.mono { font-family: var(--el-font-family-mono, monospace); }
.small { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); }
@media (max-width: 599px) {
  .w130, .w160 { width: 100%; }
}
</style>
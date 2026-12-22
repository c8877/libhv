<template>
  <div class="repo-pane">
    <div class="plg-repo-bar">
      <el-input v-model="q" size="small" placeholder="搜索名称或 ID" clearable class="repo-q">
        <template #prefix><el-icon><Search /></el-icon></template>
      </el-input>
      <span class="spacer" />
      <template v-if="selectable && sel.length">
        <span class="muted">已选 {{ sel.length }} 个</span>
        <el-button size="small" type="primary" :disabled="!canWrite" @click="$emit('batch')">批量部署…</el-button>
      </template>
      <span v-else class="muted">共 {{ filtered.length }} 个插件</span>
    </div>

    <el-table ref="tableRef" :data="paged" v-loading="loading" row-key="id" class="plg-table"
              @selection-change="onSelection">
      <el-table-column v-if="selectable && !isPhone" type="selection" width="44" />
      <el-table-column label="插件" :min-width="isPhone ? 0 : 220">
        <template #default="{ row }">
          <div class="plg-name">
            <el-link type="primary" :underline="false" @click="$emit('detail', row)">{{ row.name }}</el-link>
          </div>
          <div class="plg-id mono">{{ row.id }}</div>
          <div v-if="isPhone" class="plg-cell-sub">
            <div class="plg-cell-line">
              <el-tag size="small" effect="plain">{{ latestVer(row)?.version || '—' }}</el-tag>
              <span class="mono">{{ latestVer(row)?.arch }}</span>
              <span>{{ bytes(latestVer(row)?.size) }}</span>
              <span class="muted">{{ fmtTime(latestVer(row)?.mtime_ms) }}</span>
            </div>
            <div v-if="kind === 'relay'" class="plg-cell-line">{{ relayStateText(row) }}</div>
            <el-button v-if="versionCount(row) > 1" link type="primary" size="small"
                       class="ver-more" @click="$emit('detail', row)">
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
                     class="ver-more" @click="$emit('detail', row)">共 {{ versionCount(row) }} 个版本</el-button>
        </template>
      </el-table-column>
      <el-table-column v-if="kind === 'relay' && !isPhone" label="当前 relay" width="160">
        <template #default="{ row }">
          <el-tag size="small" effect="plain" :type="relayStateType(row)">{{ relayStateText(row) }}</el-tag>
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
      <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 250">
        <template #default="{ row }">
          <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onAction(c, row)">
            <el-button size="small">更多<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
            <template #dropdown>
              <el-dropdown-menu>
                <el-dropdown-item command="detail">详情</el-dropdown-item>
                <el-dropdown-item v-if="kind === 'agent'" command="deploy" :disabled="!canWrite">部署…</el-dropdown-item>
                <el-dropdown-item v-if="kind === 'relay'" command="install" :disabled="!canWrite">安装到本 relay…</el-dropdown-item>
                <el-dropdown-item v-if="kind === 'client'" command="copy">复制安装命令</el-dropdown-item>
                <el-dropdown-item command="download">下载最新版</el-dropdown-item>
              </el-dropdown-menu>
            </template>
          </el-dropdown>
          <template v-else>
            <el-button link type="primary" size="small" @click="$emit('detail', row)">详情</el-button>
            <el-button v-if="kind === 'agent'" link type="primary" size="small" :disabled="!canWrite"
                       @click="$emit('deploy', row, latestVer(row))">部署…</el-button>
            <el-button v-if="kind === 'relay'" link type="primary" size="small" :disabled="!canWrite"
                       @click="$emit('install-relay', row, latestVer(row))">安装到本 relay…</el-button>
            <el-button v-if="kind === 'client'" link type="primary" size="small"
                       @click="$emit('copy-cmd', row, latestVer(row))">复制安装命令</el-button>
            <el-button link type="primary" size="small" @click="$emit('download', row, latestVer(row))">下载</el-button>
          </template>
        </template>
      </el-table-column>
      <template #empty>
        <el-empty :description="q ? '没有匹配的插件' : emptyText" :image-size="54" />
      </template>
    </el-table>

    <div v-if="filtered.length > per" class="list-pager">
      <el-pagination v-model:current-page="page" :page-size="per" :total="filtered.length"
                     layout="prev, pager, next, total" background />
    </div>
  </div>
</template>

<script setup>
import { computed, ref, watch } from 'vue'
import { Search, ArrowDown } from '@element-plus/icons-vue'
import { usePaged } from '@/shared/usePaged.js'
import { bytesIec as bytes, timeShort as fmtTime } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'

const emit = defineEmits(['detail', 'deploy', 'install-relay', 'download', 'copy-cmd', 'batch', 'selection-change'])
const props = defineProps({
  kind: { type: String, required: true },
  rows: { type: Array, default: () => [] },
  loading: { type: Boolean, default: false },
  canWrite: { type: Boolean, default: false },
  selectable: { type: Boolean, default: false },
  relayState: { type: Object, default: () => ({}) },
})
const { isPhone } = useBreakpoint()
const q = ref('')
const sel = ref([])
const tableRef = ref(null)

const filtered = computed(() => {
  const kw = q.value.trim().toLowerCase()
  if (!kw) return props.rows
  return props.rows.filter((p) =>
    (p.id || '').toLowerCase().includes(kw) ||
    (p.name || '').toLowerCase().includes(kw) ||
    (p.description || '').toLowerCase().includes(kw))
})
const { page, per, rows: paged } = usePaged(filtered, { per: 20, reset: [q] })

function latestVer(row) {
  return (row && row.versions && row.versions[0]) || null
}
function versionCount(row) {
  return new Set((row.versions || []).map((v) => v.version)).size
}
function relayLocal(row) {
  return (props.relayState && props.relayState[row.id]) || null
}
function relayStateText(row) {
  const r = relayLocal(row)
  if (!r) return '未安装'
  if (r.loaded) return '已加载 v' + (r.active_version || r.version || '')
  return '未加载 v' + (r.active_version || r.version || '')
}
function relayStateType(row) {
  const r = relayLocal(row)
  if (!r) return 'info'
  return r.loaded ? 'success' : 'warning'
}
function onSelection(rows) {
  sel.value = rows || []
  emit('selection-change', sel.value)
}
function onAction(cmd, row) {
  const v = latestVer(row)
  if (cmd === 'detail') emit('detail', row)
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
  clearSelection()
})

defineExpose({ clearSelection, latestVer, versionCount })
</script>

<style scoped>
.repo-pane { min-width: 0; }
.plg-repo-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; flex-wrap: wrap; }
.repo-q { width: 240px; }
.spacer { flex: 1; }
.plg-table { width: 100%; }
.plg-name { font-weight: 500; }
.plg-id { font-size: 12px; color: var(--el-text-color-secondary); }
.mono { font-family: var(--el-font-family-mono, monospace); }
.ver-arch { margin-left: 6px; font-size: 12px; color: var(--el-text-color-secondary); }
.ver-more { margin-left: 6px; padding: 0; }
.plg-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 4px; }
.plg-cell-line { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; font-size: 12px; }
.plg-cell-desc { font-size: 12px; color: var(--el-text-color-secondary); }
@media (max-width: 599px) {
  .ver-more { display: block; margin: 2px 0 0; }
  .repo-q { width: 100%; }
}
</style>

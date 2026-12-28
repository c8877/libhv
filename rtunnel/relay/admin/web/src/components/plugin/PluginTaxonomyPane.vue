<template>
  <div class="tx-pane">
    <template v-if="section === 'types'">
        <div class="tx-bar">
          <el-button type="primary" size="small" @click="openType()">新建类型</el-button>
          <el-button size="small" :loading="loading" @click="reload">刷新</el-button>
          <span class="tx-hint muted small">共 {{ taxonomy.types.length }} 个类型 · 停用后新发布不能使用</span>
        </div>
        <el-table :data="pagedTypes" v-loading="loading" size="small" class="tx-table">
          <el-table-column label="key" width="140">
            <template #default="{ row }"><span class="mono">{{ row.key }}</span></template>
          </el-table-column>
          <el-table-column label="名称" width="150">
            <template #default="{ row }">{{ row.name }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="说明" min-width="200" show-overflow-tooltip>
            <template #default="{ row }">{{ row.description || '—' }}</template>
          </el-table-column>
          <el-table-column label="排序" width="76">
            <template #default="{ row }">{{ row.sort }}</template>
          </el-table-column>
          <el-table-column label="启用" width="76">
            <template #default="{ row }">
              <el-tag size="small" :type="row.enabled !== false ? 'success' : 'info'">
                {{ row.enabled !== false ? '启用' : '停用' }}
              </el-tag>
            </template>
          </el-table-column>
          <el-table-column label="操作" :width="isPhone ? 70 : 90">
            <template #default="{ row }">
              <el-button link type="primary" size="small" @click="openType(row)">编辑</el-button>
            </template>
          </el-table-column>
          <template #empty><el-empty description="还没有类型" :image-size="54" /></template>
        </el-table>
        <div class="list-pager">
          <el-pagination v-model:current-page="typePage" :page-size="20" :total="taxonomy.types.length"
                         layout="prev, pager, next, total" background />
        </div>
    </template>

    <template v-else-if="section === 'categories'">
        <div class="tx-bar">
          <el-button type="primary" size="small" @click="openCat()">新建分类</el-button>
          <el-button size="small" :loading="loading" @click="reload">刷新</el-button>
          <span class="tx-hint muted small">共 {{ taxonomy.categories.length }} 个分类 · 每个分类归属一个类型</span>
        </div>
        <el-table :data="pagedCats" v-loading="loading" size="small" class="tx-table">
          <el-table-column label="key" width="150">
            <template #default="{ row }"><span class="mono">{{ row.key }}</span></template>
          </el-table-column>
          <el-table-column label="所属类型" width="130">
            <template #default="{ row }">{{ typeName(row.type_key) }}</template>
          </el-table-column>
          <el-table-column label="名称" width="140">
            <template #default="{ row }">{{ row.name }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="说明" min-width="180" show-overflow-tooltip>
            <template #default="{ row }">{{ row.description || '—' }}</template>
          </el-table-column>
          <el-table-column label="排序" width="76">
            <template #default="{ row }">{{ row.sort }}</template>
          </el-table-column>
          <el-table-column label="启用" width="76">
            <template #default="{ row }">
              <el-tag size="small" :type="row.enabled !== false ? 'success' : 'info'">
                {{ row.enabled !== false ? '启用' : '停用' }}
              </el-tag>
            </template>
          </el-table-column>
          <el-table-column label="操作" :width="isPhone ? 70 : 90">
            <template #default="{ row }">
              <el-button link type="primary" size="small" @click="openCat(row)">编辑</el-button>
            </template>
          </el-table-column>
          <template #empty><el-empty description="还没有分类" :image-size="54" /></template>
        </el-table>
        <div class="list-pager">
          <el-pagination v-model:current-page="catPage" :page-size="20" :total="taxonomy.categories.length"
                         layout="prev, pager, next, total" background />
        </div>
    </template>

    <template v-else-if="section === 'tags'">
        <div class="tx-tags-layout">
        <el-card shadow="never" class="tx-card tx-card-alias">
          <template #header>
            <div class="tx-card-head"><span>标签别名</span><span class="muted small">搜索与展示时把别名归并到主标签</span></div>
          </template>
          <el-form inline size="small" @submit.prevent>
            <el-form-item label="别名">
              <el-input v-model="al.alias" placeholder="legacy-tag" class="w160" />
            </el-form-item>
            <el-form-item label="主标签">
              <el-select v-model="al.tag" filterable allow-create default-first-option
                         placeholder="选择或输入主标签" class="w180">
                <el-option v-for="t in taxonomy.tags" :key="t.tag" :label="t.tag" :value="t.tag" />
              </el-select>
            </el-form-item>
            <el-form-item>
              <el-button type="primary" :loading="al.busy" @click="addAlias">添加别名</el-button>
            </el-form-item>
          </el-form>
          <el-table :data="pagedAliases" size="small" class="tx-table">
            <el-table-column label="别名" width="180">
              <template #default="{ row }"><span class="mono">{{ row.alias }}</span></template>
            </el-table-column>
            <el-table-column label="主标签" min-width="160">
              <template #default="{ row }"><span class="mono">{{ row.tag }}</span></template>
            </el-table-column>
            <el-table-column label="操作" width="90">
              <template #default="{ row }">
                <el-button link type="danger" size="small" @click="removeAlias(row)">删除</el-button>
              </template>
            </el-table-column>
            <template #empty><el-empty description="还没有标签别名" :image-size="54" /></template>
          </el-table>
          <div v-if="taxonomy.aliases.length > 20" class="list-pager">
            <el-pagination v-model:current-page="aliasPage" :page-size="20" :total="taxonomy.aliases.length"
                           layout="prev, pager, next, total" background />
          </div>
        </el-card>

        <el-card shadow="never" class="tx-card tx-card-merge">
          <template #header>
            <div class="tx-card-head"><span>合并标签</span><span class="muted small">把 from 的使用记录与别名合并到 to</span></div>
          </template>
          <el-form inline size="small" @submit.prevent>
            <el-form-item label="从">
              <el-select v-model="mg.from" filterable placeholder="待合并标签" class="w180">
                <el-option v-for="t in taxonomy.tags" :key="t.tag" :label="t.tag" :value="t.tag" />
              </el-select>
            </el-form-item>
            <el-form-item label="到">
              <el-select v-model="mg.to" filterable placeholder="目标标签" class="w180">
                <el-option v-for="t in taxonomy.tags" :key="t.tag" :label="t.tag" :value="t.tag" />
              </el-select>
            </el-form-item>
            <el-form-item>
              <el-button type="warning" plain :loading="mg.busy" :disabled="!mg.from || !mg.to"
                         @click="mergeTags">合并</el-button>
            </el-form-item>
          </el-form>
          <div class="muted small tx-merge-tip">合并后源标签将并入目标标签，使用数同步累加；操作不可撤销，请先核对。</div>
        </el-card>
        </div>

        <el-card shadow="never" class="tx-card tx-card-usage">
          <template #header>
            <div class="tx-card-head"><span>标签使用情况</span><span class="muted small">共 {{ taxonomy.tags.length }} 个</span></div>
          </template>
          <el-table :data="pagedTags" size="small" class="tx-table">
            <el-table-column label="标签" min-width="180">
              <template #default="{ row }"><span class="mono">{{ row.tag }}</span></template>
            </el-table-column>
            <el-table-column label="展示名" min-width="140">
              <template #default="{ row }">{{ row.display || row.tag }}</template>
            </el-table-column>
            <el-table-column label="使用数" width="90">
              <template #default="{ row }">{{ row.usage_count || 0 }}</template>
            </el-table-column>
            <template #empty><el-empty description="还没有标签" :image-size="54" /></template>
          </el-table>
          <div class="list-pager">
            <el-pagination v-model:current-page="tagPage" :page-size="20" :total="taxonomy.tags.length"
                           layout="prev, pager, next, total" background />
          </div>
        </el-card>
    </template>

    <el-dialog v-model="dlg.open" :title="dlgTitle" :width="isPhone ? '94%' : '540px'" :close-on-click-modal="false" class="tx-dialog">
      <el-form ref="dlgFormRef" :model="dlg.form" :rules="dlgRules" label-position="top" size="small" class="tx-dlg-form">
        <el-form-item label="key" prop="key">
          <el-input v-model="dlg.form.key" :disabled="dlg.editing" placeholder="小写字母/数字/-_，<=32" />
        </el-form-item>
        <el-form-item v-if="dlg.kind === 'category'" label="所属类型" prop="type_key">
          <el-select v-model="dlg.form.type_key" class="w-full">
            <el-option v-for="t in taxonomy.types" :key="t.key" :label="(t.name || t.key) + ' (' + t.key + ')'"
                       :value="t.key" />
          </el-select>
        </el-form-item>
        <el-form-item label="名称" prop="name">
          <el-input v-model="dlg.form.name" placeholder="展示名称" />
        </el-form-item>
        <el-form-item label="说明">
          <el-input v-model="dlg.form.description" type="textarea" :rows="2" />
        </el-form-item>
        <el-form-item label="排序">
          <el-input-number v-model="dlg.form.sort" :min="0" :max="9999" :step="1" />
        </el-form-item>
        <el-form-item label="启用">
          <el-switch v-model="dlg.form.enabled" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="dlg.open = false">取消</el-button>
        <el-button type="primary" :loading="dlg.saving" @click="submitDlg">保存</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { usePaged } from '@/shared/usePaged.js'
import { loadTaxonomy, taxonomy, typeName } from '@/shared/plugin-taxonomy.js'

defineProps({ section: { type: String, default: 'types' } })
const { isPhone } = useBreakpoint()
const loading = ref(false)

async function reload() {
  loading.value = true
  try {
    await loadTaxonomy(true)
  } finally {
    loading.value = false
  }
}

const { page: typePage, rows: pagedTypes } = usePaged(computed(() => taxonomy.types), { per: 20 })
const { page: catPage, rows: pagedCats } = usePaged(computed(() => taxonomy.categories), { per: 20 })
const { page: aliasPage, rows: pagedAliases } = usePaged(computed(() => taxonomy.aliases), { per: 20 })
const { page: tagPage, rows: pagedTags } = usePaged(computed(() => taxonomy.tags), { per: 20 })

const dlg = reactive({
  open: false, saving: false, kind: 'type', editing: false,
  form: { key: '', type_key: '', name: '', description: '', sort: 0, enabled: true },
})
const dlgFormRef = ref(null)
const keyPattern = /^[a-z][a-z0-9_-]{1,31}$/
const dlgRules = computed(() => ({
  key: [
    { required: true, message: 'key 不能为空', trigger: 'blur' },
    { pattern: keyPattern, message: '2-32 位小写字母开头，可含数字、_ 和 -', trigger: 'blur' },
  ],
  name: [{ required: true, message: '名称不能为空', trigger: 'blur' }],
  type_key: dlg.kind === 'category'
    ? [{ required: true, message: '请选择所属类型', trigger: 'change' }]
    : [],
}))
const dlgTitle = computed(() => {
  const what = dlg.kind === 'type' ? '类型' : '功能分类'
  return (dlg.editing ? '编辑' : '新建') + what
})

function openType(row) {
  dlg.kind = 'type'
  dlg.editing = !!row
  dlg.form = row
    ? { key: row.key, type_key: '', name: row.name || '', description: row.description || '',
        sort: Number(row.sort || 0), enabled: row.enabled !== false }
    : { key: '', type_key: '', name: '', description: '', sort: 0, enabled: true }
  dlg.open = true
  if (dlgFormRef.value) dlgFormRef.value.clearValidate()
}
function openCat(row) {
  dlg.kind = 'category'
  dlg.editing = !!row
  dlg.form = row
    ? { key: row.key, type_key: row.type_key || '', name: row.name || '',
        description: row.description || '', sort: Number(row.sort || 0), enabled: row.enabled !== false }
    : { key: '', type_key: '', name: '', description: '', sort: 0, enabled: true }
  dlg.open = true
  if (dlgFormRef.value) dlgFormRef.value.clearValidate()
}

async function submitDlg() {
  if (dlgFormRef.value) {
    try {
      await dlgFormRef.value.validate()
    } catch (e) {
      return
    }
  }
  dlg.saving = true
  try {
    const f = dlg.form
    if (dlg.kind === 'type') {
      const body = { key: f.key.trim(), name: f.name.trim(), description: f.description || '',
        sort: Number(f.sort) || 0, enabled: !!f.enabled }
      if (dlg.editing) await Api.patch('/api/v1/plugin-taxonomy/types/' + encodeURIComponent(f.key), body)
      else await Api.post('/api/v1/plugin-taxonomy/types', body)
    } else {
      const body = { key: f.key.trim(), type_key: f.type_key, name: f.name.trim(),
        description: f.description || '', sort: Number(f.sort) || 0, enabled: !!f.enabled }
      if (dlg.editing) await Api.patch('/api/v1/plugin-taxonomy/categories/' + encodeURIComponent(f.key), body)
      else await Api.post('/api/v1/plugin-taxonomy/categories', body)
    }
    ElMessage.success('已保存')
    dlg.open = false
    await reload()
  } catch (e) {
    ElMessage.error('保存失败：' + (e.message || e))
  } finally {
    dlg.saving = false
  }
}

// ---- 标签别名 / 合并 ----
const al = reactive({ alias: '', tag: '', busy: false })
async function addAlias() {
  if (!al.alias.trim() || !al.tag.trim()) {
    ElMessage.warning('别名和主标签都要填写')
    return
  }
  al.busy = true
  try {
    await Api.post('/api/v1/plugin-taxonomy/aliases', { alias: al.alias.trim(), tag: al.tag.trim() })
    ElMessage.success('已添加别名')
    al.alias = ''
    al.tag = ''
    await reload()
  } catch (e) {
    ElMessage.error('添加失败：' + (e.message || e))
  } finally {
    al.busy = false
  }
}
async function removeAlias(row) {
  try {
    await ElMessageBox.confirm('删除别名 ' + row.alias + ' → ' + row.tag + '？', '删除别名', { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.del('/api/v1/plugin-taxonomy/aliases/' + encodeURIComponent(row.alias))
    ElMessage.success('已删除别名')
    await reload()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}

const mg = reactive({ from: '', to: '', busy: false })
async function mergeTags() {
  if (!mg.from || !mg.to) return
  if (mg.from === mg.to) {
    ElMessage.warning('合并的源标签和目标标签不能相同')
    return
  }
  try {
    await ElMessageBox.confirm('把标签「' + mg.from + '」合并到「' + mg.to + '」？该操作不可撤销。',
      '合并标签', { type: 'warning' })
  } catch (e) {
    return
  }
  mg.busy = true
  try {
    await Api.post('/api/v1/plugin-taxonomy/tags/merge', { from: mg.from, to: mg.to })
    ElMessage.success('已合并')
    mg.from = ''
    mg.to = ''
    await reload()
  } catch (e) {
    ElMessage.error('合并失败：' + (e.message || e))
  } finally {
    mg.busy = false
  }
}

onMounted(() => {
  reload()
})

defineExpose({ reload })
</script>

<style scoped>
.tx-pane { min-width: 0; }
.tx-bar {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  margin-bottom: 10px;
  padding: 10px 12px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
}
.tx-hint { margin-left: auto; }
.tx-table { width: 100%; }
.tx-table :deep(.el-table__inner-wrapper) { overflow-x: auto; }
.tx-table :deep(.el-table__body-wrapper) { overflow-x: visible; }
.tx-table :deep(.el-table__empty-block) { min-height: 120px; }
.tx-tags-layout {
  display: grid;
  grid-template-columns: minmax(0, 1.3fr) minmax(280px, 1fr);
  gap: 12px;
  align-items: start;
  margin-bottom: 12px;
}
.tx-card { min-width: 0; margin-bottom: 0; }
.tx-card :deep(.el-card__header) { padding: 10px 14px; }
.tx-card :deep(.el-card__body) { padding: 14px 14px 10px; }
.tx-card-head { display: flex; align-items: baseline; gap: 8px; flex-wrap: wrap; font-weight: 600; }
.tx-card-alias :deep(.el-form) { display: flex; align-items: flex-start; gap: 0 10px; flex-wrap: wrap; }
.tx-card-alias :deep(.el-form-item) { margin-bottom: 10px; margin-right: 0; }
.tx-card-merge :deep(.el-form) { display: flex; align-items: flex-start; gap: 0 10px; flex-wrap: wrap; }
.tx-card-merge :deep(.el-form-item) { margin-bottom: 10px; margin-right: 0; }
.tx-merge-tip { margin: 0 0 6px; line-height: 1.55; }
.tx-card-usage { margin-top: 0; }
.tx-card-usage :deep(.list-pager) { margin-top: 10px; }
.w160 { width: 160px; }
.w180 { width: 180px; }
.w-full { width: 100%; }
.tx-dlg-form :deep(.el-form-item) { margin-bottom: 14px; }
.tx-dlg-form :deep(.el-input-number) { width: 100%; }
.mono { font-family: var(--el-font-family-mono, monospace); }
.small { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); }
@media (max-width: 999px) {
  .tx-tags-layout { grid-template-columns: minmax(0, 1fr); }
}
@media (max-width: 599px) {
  .tx-hint { margin-left: 0; flex-basis: 100%; }
  .w160, .w180 { width: 100%; }
  .tx-card-alias :deep(.el-form-item),
  .tx-card-merge :deep(.el-form-item) { width: 100%; }
  .tx-card-alias :deep(.el-select),
  .tx-card-merge :deep(.el-select) { width: 100%; }
}
</style>
<template>
  <div class="panel">
    <div class="panel-head">
      <h2>填表提示词</h2>
      <span class="muted">
        按 URL + 表单 id 登记；页面只要写 <code>form-key</code>，字段与提示词都从这里取
      </span>
      <span class="spacer" />
      <el-button size="small" :loading="loading" @click="load">刷新</el-button>
      <el-button v-if="canWrite" size="small" type="primary" @click="openNew">+ 新增</el-button>
    </div>

    <div class="toolbar">
      <el-input v-model="q" size="small" clearable class="w260" placeholder="搜索表单 / 页面 / URL"
                @keyup.enter="() => {}" />
      <span class="muted small">
        共 {{ rows.length }} 张表，{{ enabledCount }} 张已启用；关掉的行页面上的 ✦ 不再出现
      </span>
    </div>

    <el-table :data="shown" size="small" v-loading="loading" row-key="form_key">
      <el-table-column label="表单" min-width="200" prop="title" sortable :sort-orders="TEXT_ORDERS">
        <template #default="{ row }">
          <div class="mono key">{{ row.form_key }}</div>
          <div class="muted small">{{ row.title || '—' }}</div>
        </template>
      </el-table-column>
      <el-table-column label="页面" min-width="120" prop="page" sortable :sort-orders="TEXT_ORDERS">
        <template #default="{ row }">
          <div>{{ row.page || '—' }}</div>
          <div class="mono muted small">{{ row.route || '' }}</div>
        </template>
      </el-table-column>
      <el-table-column label="字段" width="90" prop="field_count" sortable
                       :sort-by="(r) => (r.fields || []).length" :sort-orders="NUM_ORDERS">
        <template #default="{ row }">{{ (row.fields || []).length }}</template>
      </el-table-column>
      <el-table-column label="状态" width="110" prop="enabled" sortable
                       :sort-by="(r) => (r.enabled ? 1 : 0)" :sort-orders="NUM_ORDERS">
        <template #default="{ row }">
          <el-tag :type="row.enabled ? 'success' : 'info'" size="small">
            {{ row.enabled ? '启用' : '已关闭' }}
          </el-tag>
          <el-tag v-if="!row.builtin" size="small" type="warning" effect="plain" class="ml4">改过</el-tag>
        </template>
      </el-table-column>
      <el-table-column label="更新" width="150" prop="updated_ms" sortable :sort-orders="NUM_ORDERS">
        <template #default="{ row }">
          <span class="muted small">{{ row.updated_ms ? time(row.updated_ms) : '内置' }}</span>
        </template>
      </el-table-column>
      <el-table-column label="操作" :width="canWrite ? 150 : 70" fixed="right">
        <template #default="{ row }">
          <template v-if="canWrite">
            <el-button size="small" link type="primary" @click="openEdit(row)">编辑</el-button>
            <el-button size="small" link @click="copyKey(row)">复制 key</el-button>
          </template>
          <span v-else class="muted">—</span>
        </template>
      </el-table-column>
      <template #empty>
        <el-empty description="还没有登记任何表单" :image-size="60" />
      </template>
    </el-table>

    <el-drawer v-model="dlg.open" :title="dlg.isNew ? '登记新表单' : '编辑提示词'" size="560px">
      <el-form ref="formRef" :model="dlg" :rules="rules" label-width="92px" class="ff">
        <el-form-item label="form-key" prop="form_key">
          <el-input v-model="dlg.form_key" :disabled="!dlg.isNew" placeholder="sysop.network.net_static"
                    maxlength="96" />
        </el-form-item>
        <el-form-item label="名称" prop="title">
          <el-input v-model="dlg.title" maxlength="48" placeholder="网络 · 静态地址" />
        </el-form-item>
        <el-form-item label="页面" prop="page">
          <el-input v-model="dlg.page" maxlength="48" placeholder="sysop.network" />
        </el-form-item>
        <el-form-item label="动作">
          <el-input v-model="dlg.action" maxlength="32" placeholder="net_static" />
        </el-form-item>
        <el-form-item label="URL">
          <el-input v-model="dlg.route" maxlength="96" placeholder="#/agents/:devid" />
        </el-form-item>
        <el-form-item label="启用">
          <el-switch v-model="dlg.enabled" />
          <span class="muted small ml8">关闭后页面上不再出现 AI 入口</span>
        </el-form-item>

        <el-form-item label="字段定义">
          <el-input v-model="dlg.fieldsText" type="textarea" :rows="6" class="mono"
                    placeholder='[{"key":"cidr","label":"地址/前缀","type":"cidr","required":true}]' />
          <div class="muted small">
            key 必须和页面 v-model 上的字段名一致；type 取 text / cidr / ip / dns / int / bool / enum
          </div>
        </el-form-item>
        <el-form-item label="示例句子">
          <el-input v-model="dlg.chipsText" type="textarea" :rows="2"
                    placeholder='["同网段找个没被占用的地址","避开 DHCP 池"]' />
          <div class="muted small">显示成气泡里的快捷按钮，一行一句也行</div>
        </el-form-item>
        <el-form-item label="提示词" prop="prompt">
          <el-input v-model="dlg.prompt" type="textarea" :rows="10" maxlength="4000" show-word-limit
                    placeholder="只写这张表独有的约束；输出格式、只能用给定字段这些通用规则由服务端统一注入" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button v-if="!dlg.isNew && dlg.has_builtin" @click="resetBuiltin">恢复内置</el-button>
        <span class="spacer" />
        <el-button @click="dlg.open = false">取消</el-button>
        <el-button type="primary" :loading="dlg.saving" @click="save">保存</el-button>
      </template>
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api'
import { can } from '@/shared/store'
import { copyText, time } from '@/shared/utils'
import { NUM_ORDERS, TEXT_ORDERS } from '@/shared/tableSort'

const rows = ref([])
const loading = ref(false)
const q = ref('')
const canWrite = computed(() => can('settings.write'))

const shown = computed(() => {
  const s = q.value.trim().toLowerCase()
  if (!s) return rows.value
  return rows.value.filter((r) =>
    [r.form_key, r.title, r.page, r.route].some((v) => (v || '').toLowerCase().includes(s)))
})
const enabledCount = computed(() => rows.value.filter((r) => r.enabled).length)

async function load() {
  loading.value = true
  try {
    const r = await Api.get('/api/v1/ai/forms')
    rows.value = (r && r.rows) || []
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    loading.value = false
  }
}

const formRef = ref(null)
const dlg = reactive({
  open: false, isNew: false, saving: false, has_builtin: false,
  form_key: '', title: '', page: '', action: '', route: '', enabled: true,
  fieldsText: '', chipsText: '', prompt: '',
})
const rules = {
  form_key: [
    { required: true, message: '请填写 form-key', trigger: 'blur' },
    { pattern: /^[a-z0-9._-]+$/, message: '只能用小写字母、数字、点、下划线和连字符', trigger: 'blur' },
  ],
  title: [{ required: true, message: '请填写名称', trigger: 'blur' }],
  page: [{ required: true, message: '请填写页面标识', trigger: 'blur' }],
  prompt: [{ required: true, message: '提示词不能为空', trigger: 'blur' }],
}

function fill(row) {
  dlg.isNew = !row
  dlg.form_key = row ? row.form_key : ''
  dlg.title = row ? row.title : ''
  dlg.page = row ? row.page : ''
  dlg.action = row ? row.action : ''
  dlg.route = row ? row.route : ''
  dlg.enabled = row ? !!row.enabled : true
  dlg.has_builtin = row ? !!row.has_builtin : false
  dlg.fieldsText = JSON.stringify((row && row.fields) || [], null, 2)
  dlg.chipsText = JSON.stringify((row && row.chips) || [], null, 2)
  dlg.prompt = row ? row.prompt : ''
  dlg.open = true
}

function openNew() {
  fill(null)
}

function openEdit(row) {
  fill(row)
}

// JSON 两个框允许宽松输入：一行一句也收
function parseList(text, what) {
  const s = (text || '').trim()
  if (!s) return []
  try {
    const j = JSON.parse(s)
    if (!Array.isArray(j)) throw new Error(what + ' 要是数组')
    return j
  } catch (e) {
    const lines = s.split('\n').map((x) => x.trim()).filter(Boolean)
    if (!lines.length) return []
    if (what === '示例句子') return lines
    throw new Error(what + ' 不是合法 JSON：' + e.message)
  }
}

async function save() {
  if (!formRef.value) return
  const ok = await formRef.value.validate().catch(() => false)
  if (!ok) return
  let fields
  let chips
  try {
    fields = parseList(dlg.fieldsText, '字段定义')
    chips = parseList(dlg.chipsText, '示例句子')
  } catch (e) {
    ElMessage.error(e.message)
    return
  }
  for (const f of fields) {
    if (!f || typeof f.key !== 'string' || !/^[a-z0-9_]+$/.test(f.key)) {
      ElMessage.error('字段定义里每项都要有合法的 key（小写字母/数字/下划线）')
      return
    }
  }
  dlg.saving = true
  try {
    await Api.put('/api/v1/ai/forms/' + encodeURIComponent(dlg.form_key), {
      title: dlg.title,
      page: dlg.page,
      action: dlg.action,
      route: dlg.route,
      enabled: dlg.enabled,
      prompt: dlg.prompt,
      fields,
      chips,
    })
    ElMessage.success('已保存')
    dlg.open = false
    await load()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    dlg.saving = false
  }
}

async function resetBuiltin() {
  const ok = await ElMessageBox.confirm(
    '把提示词和字段恢复成程序内置的默认值？自己改的内容会丢掉。', '恢复内置',
    { type: 'warning' }).catch(() => false)
  if (!ok) return
  try {
    await Api.del('/api/v1/ai/forms/' + encodeURIComponent(dlg.form_key))
    ElMessage.success('已恢复内置')
    dlg.open = false
    await load()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

async function copyKey(row) {
  await copyText(row.form_key)
}

onMounted(load)
</script>

<style scoped>
.w260 { width: 260px; }
.ml4 { margin-left: 4px; }
.ml8 { margin-left: 8px; }
.key { font-size: 12px; }
.ff :deep(textarea) { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 12px; }
</style>

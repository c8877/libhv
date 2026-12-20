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

    <el-table :data="paged" size="small" v-loading="loading" row-key="form_key">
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
      <el-table-column label="近 30 天" width="150" prop="assist_count" sortable
                       :sort-by="(r) => r.adopt_count || 0" :sort-orders="NUM_ORDERS">
        <template #default="{ row }">
          <span v-if="!row.assist_count" class="muted small">—</span>
          <div v-else class="small">
            <el-tooltip content="采纳率：生成后被点「填入」的比例" placement="top">
              <span>用 {{ row.adopt_count }}/{{ row.assist_count }}
                <span class="muted">· {{ pct(row.adopt_count, row.assist_count) }}</span></span>
            </el-tooltip>
            <el-tooltip v-if="row.submit_count"
                        content="改后编辑率：提交时值和建议不一样的比例，越低越好" placement="top">
              <span class="muted"> 改 {{ row.edited_count }}/{{ row.submit_count }}
                · {{ pct(row.edited_count, row.submit_count) }}</span>
            </el-tooltip>
          </div>
        </template>
      </el-table-column>
      <el-table-column label="更新" width="150" prop="updated_ms" sortable :sort-orders="NUM_ORDERS">
        <template #default="{ row }">
          <span class="muted small">{{ row.updated_ms ? time(row.updated_ms) : '内置' }}</span>
        </template>
      </el-table-column>
      <el-table-column label="操作" :width="canWrite ? 200 : 70" fixed="right">
        <template #default="{ row }">
          <template v-if="canWrite">
            <el-button size="small" link type="primary" @click="openEdit(row)">编辑</el-button>
            <el-button size="small" link @click="openHistory(row)">历史</el-button>
            <el-button size="small" link @click="copyKey(row)">复制 key</el-button>
          </template>
          <span v-else class="muted">—</span>
        </template>
      </el-table-column>
      <template #empty>
        <el-empty description="还没有登记任何表单" :image-size="60" />
      </template>
    </el-table>

    <div v-if="shown.length > per" class="list-pager">
      <el-pagination v-model:current-page="page" :page-size="per" :total="shown.length"
                     layout="prev, pager, next, total" background />
    </div>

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
        <el-form-item label="字段级提示词">
          <div class="muted small fp-tip">
            点输入框旁边的单个 ✦ 时只用下面这一段，不再套用上面的整表提示词。留空则按字段类型用通用规则。
          </div>
          <div v-for="f in fieldKeys" :key="f.key" class="fp-row">
            <div class="fp-k"><span class="mono">{{ f.key }}</span> <span class="muted small">{{ f.label }}</span></div>
            <el-input v-model="dlg.fieldPrompts[f.key]" type="textarea" :rows="2"
                      maxlength="600" show-word-limit
                      :placeholder="'只针对「' + f.label + '」这个值的要求'" />
          </div>
          <div v-if="!fieldKeys.length" class="muted small">先填写上面的字段定义</div>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button v-if="!dlg.isNew && dlg.has_builtin" @click="resetBuiltin">恢复内置</el-button>
        <span class="spacer" />
        <el-button @click="dlg.open = false">取消</el-button>
        <el-button type="primary" :loading="dlg.saving" @click="save">保存</el-button>
      </template>
    </el-drawer>

    <el-drawer v-model="hist.open" :title="'改动历史 · ' + hist.key" size="520px">
      <el-empty v-if="!hist.rows.length" description="这张表还没有改过，当前就是第一版。" :image-size="50" />
      <el-table v-else :data="hist.rows" size="small" highlight-current-row @row-click="pickVersion">
        <el-table-column label="时间" width="150">
          <template #default="{ row }"><span class="small">{{ time(row.saved_ms) }}</span></template>
        </el-table-column>
        <el-table-column label="保存人" prop="saved_by" width="110" show-overflow-tooltip />
        <el-table-column label="提示词" min-width="160" show-overflow-tooltip>
          <template #default="{ row }"><span class="muted small">{{ (row.prompt || '').slice(0, 40) }}</span></template>
        </el-table-column>
      </el-table>
      <template v-if="hist.picked">
        <div class="hist-h">
          第 {{ hist.picked.id }} 版 · {{ time(hist.picked.saved_ms) }} · {{ hist.picked.saved_by || '—' }}
        </div>
        <pre class="hist-prompt">{{ hist.picked.prompt }}</pre>
        <el-button type="primary" size="small" :loading="hist.restoring" @click="restoreVersion">
          回滚到这一版
        </el-button>
        <span class="muted small ml8">会写回当前提示词，并作为新的一版记录</span>
      </template>
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api'
import { usePaged } from '@/shared/usePaged'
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
const { page, per, rows: paged } = usePaged(shown, { per: 20, reset: [q] })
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
  fieldsText: '', chipsText: '', prompt: '', fieldPrompts: {},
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
  dlg.fieldPrompts = { ...((row && row.field_prompts) || {}) }
  dlg.open = true
}

// 字段级提示词按「字段定义」里的 key 逐个给输入框；定义改坏了就先不显示
const fieldKeys = computed(() => {
  try {
    const arr = JSON.parse(dlg.fieldsText || '[]')
    if (!Array.isArray(arr)) return []
    return arr.filter((f) => f && typeof f.key === 'string')
      .map((f) => ({ key: f.key, label: f.label || f.key }))
  } catch (e) {
    return []
  }
})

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
    if (!f || typeof f.key !== 'string' || !/^[A-Za-z0-9_]+$/.test(f.key)) {
      ElMessage.error('字段定义里每项都要有合法的 key（字母/数字/下划线）')
      return
    }
  }
  dlg.saving = true
  try {
    const field_prompts = {}
    for (const f of fields) {
      const t = (dlg.fieldPrompts[f.key] || '').trim()
      if (t) field_prompts[f.key] = t
    }
    await Api.put('/api/v1/ai/forms/' + encodeURIComponent(dlg.form_key), {
      title: dlg.title,
      page: dlg.page,
      action: dlg.action,
      route: dlg.route,
      enabled: dlg.enabled,
      prompt: dlg.prompt,
      fields,
      chips,
      field_prompts,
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

function pct(a, b) {
  return b ? Math.round((a / b) * 100) + '%' : '—'
}

async function copyKey(row) {
  await copyText(row.form_key)
}

// ---- 改动历史：列出版本、看全文、回滚
const hist = reactive({ open: false, key: '', rows: [], picked: null, restoring: false })

async function openHistory(row) {
  hist.key = row.form_key
  hist.picked = null
  hist.rows = []
  hist.open = true
  try {
    const r = await Api.get('/api/v1/ai/forms/' + encodeURIComponent(row.form_key) + '/versions')
    hist.rows = (r && r.rows) || []
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

function pickVersion(row) {
  hist.picked = row
}

async function restoreVersion() {
  if (!hist.picked) return
  const ok = await ElMessageBox.confirm(
    '把提示词回滚到第 ' + hist.picked.id + ' 版？当前内容会先存进历史，可以再回滚回来。', '回滚',
    { type: 'warning' }).catch(() => false)
  if (!ok) return
  hist.restoring = true
  try {
    await Api.put('/api/v1/ai/forms/' + encodeURIComponent(hist.key) +
      '/versions/' + hist.picked.id, {})
    ElMessage.success('已回滚')
    hist.open = false
    await load()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    hist.restoring = false
  }
}

onMounted(load)
</script>

<style scoped>
.w260 { width: 260px; }
.ml4 { margin-left: 4px; }
.ml8 { margin-left: 8px; }
.key { font-size: 12px; }
.ff :deep(textarea) { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 12px; }
.hist-h { margin: 14px 0 6px; font-size: 12px; color: var(--el-text-color-secondary); }
.hist-prompt {
  margin: 0 0 12px;
  padding: 10px;
  white-space: pre-wrap;
  word-break: break-word;
  font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
  font-size: 12px;
  line-height: 1.6;
  background: var(--el-fill-color-lighter);
  border-radius: 4px;
}
.fp-tip { margin-bottom: 8px; }
.fp-row { width: 100%; margin-bottom: 10px; }
.fp-k { margin-bottom: 4px; font-size: 12px; }
</style>

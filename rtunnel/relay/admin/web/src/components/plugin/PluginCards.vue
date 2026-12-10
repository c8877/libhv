<template>
  <div class="plg-cards">
    <section v-for="c in cards" :key="cardKey(c)" class="plg-card">
      <div class="plg-card-h">
        <span class="plg-card-t">{{ c.title || '' }}</span>
        <span v-if="c.sub" class="plg-sub">{{ c.sub }}</span>
        <span class="spacer" />
        <el-tag v-if="c.tag" size="small" effect="plain">{{ c.tag }}</el-tag>
        <el-button v-if="c.load" size="small" :loading="st(c).loading" @click="loadCard(c)">刷新</el-button>
      </div>

      <el-alert v-if="st(c).err" type="error" :closable="false" show-icon :title="st(c).err" />

      <template v-if="c.type === 'kv'">
        <el-descriptions :column="c.columns || 2" border size="small" class="plg-kv">
          <el-descriptions-item v-for="it in c.items || []" :key="it.key" :label="it.label">
            <span :class="{ mono: it.format === 'mono' }">{{ fmt(vget(st(c).data, it.key), it.format) }}</span>
          </el-descriptions-item>
        </el-descriptions>
      </template>

      <template v-else-if="c.type === 'table'">
        <el-table :data="pageRows(c)" size="small" class="plg-table" :max-height="c.max_height || 460"
                  @sort-change="(e) => onSort(c, e)">
          <el-table-column v-for="col in c.columns || []" :key="col.key" :prop="col.key" :label="col.label"
                           :width="col.width" :min-width="col.min_width || 120"
                           :sortable="col.sortable === false ? false : 'custom'"
                           :align="col.align || 'left'" show-overflow-tooltip>
            <template #default="{ row }">
              <el-tag v-if="col.format === 'tag'" size="small" effect="plain"
                      :type="tagType(row[col.key])">{{ fmt(row[col.key], col.format, col) }}</el-tag>
              <span v-else :class="{ mono: col.format === 'mono' }">{{ fmt(row[col.key], col.format, col) }}</span>
            </template>
          </el-table-column>
          <el-table-column v-if="(c.actions || []).length" label="操作" :width="c.action_width || 150" fixed="right">
            <template #default="{ row }">
              <el-button v-for="a in visibleActions(c, row)" :key="a.label" link size="small"
                         :type="a.danger ? 'danger' : 'primary'"
                         :disabled="!canWrite && writeOps.includes(a.op)"
                         @click="runAction(c, a, row)">
                {{ a.label }}
              </el-button>
            </template>
          </el-table-column>
          <template #empty>
            <el-empty :description="c.empty || '暂无数据'" :image-size="46" />
          </template>
        </el-table>
        <div v-if="(rows(c).length || 0) > pageSize(c)" class="plg-pager">
          <el-pagination layout="prev, pager, next" :total="rows(c).length"
                         :page-size="pageSize(c)" :current-page="st(c).page"
                         @current-change="(p) => (st(c).page = p)" />
        </div>
      </template>

      <template v-else-if="c.type === 'form'">
        <el-form :model="st(c).form" label-width="96px" class="plg-form" @submit.prevent>
          <el-form-item v-for="f in visibleFields(c)" :key="f.key" :label="f.label"
                        :required="!!f.required">
            <el-select v-if="f.type === 'select'" v-model="st(c).form[f.key]" :placeholder="f.placeholder || ''"
                       filterable clearable class="plg-field">
              <el-option v-for="o in optionsOf(c, f)" :key="o.value" :label="o.label" :value="o.value" />
            </el-select>
            <el-switch v-else-if="f.type === 'switch'" v-model="st(c).form[f.key]" />
            <el-input-number v-else-if="f.type === 'number'" v-model="st(c).form[f.key]" :min="f.min" :max="f.max"
                             controls-position="right" class="plg-field" />
            <el-input v-else-if="f.type === 'textarea'" v-model="st(c).form[f.key]" type="textarea"
                      :rows="f.rows || 3" :placeholder="f.placeholder || ''" class="plg-field" />
            <el-input v-else v-model="st(c).form[f.key]" :placeholder="f.placeholder || '请输入'"
                      :type="f.type === 'password' ? 'password' : 'text'" clearable class="plg-field" />
            <div v-if="f.hint" class="plg-hint">{{ f.hint }}</div>
          </el-form-item>
          <div class="plg-form-acts">
            <el-button type="primary" :loading="st(c).saving"
                       :disabled="formInvalid(c) || (!canWrite && writeOps.includes(c.submit))"
                       @click="submitForm(c)">{{ c.submit_text || '提交' }}</el-button>
          </div>
        </el-form>
      </template>

      <template v-else-if="c.type === 'text'">
        <div v-if="c.meta && c.meta.length" class="plg-meta">
          <el-tag v-for="m in c.meta" :key="m.key" size="small" effect="plain">
            {{ m.label }}{{ fmt(vget(st(c).data, m.key), m.format) }}
          </el-tag>
          <span class="spacer" />
          <el-button link type="primary" size="small" @click="copyText(textOf(c))">复制</el-button>
        </div>
        <pre class="plg-pre">{{ textOf(c) }}</pre>
      </template>

      <template v-else-if="c.type === 'actions'">
        <div class="plg-actions">
          <el-button v-for="a in c.items || []" :key="a.label" :type="a.danger ? 'danger' : 'primary'"
                     :loading="st(c).saving" :disabled="!canWrite && writeOps.includes(a.op)"
                     @click="runAction(c, a, null)">
            {{ a.label }}
          </el-button>
        </div>
      </template>

      <div v-else-if="c.type !== 'html'" class="plg-hint">未知卡片类型：{{ c.type }}</div>
    </section>
  </div>
</template>

<script setup>
import { onMounted, reactive, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { copyText } from '@/shared/utils.js'

const props = defineProps({
  cards: { type: Array, default: () => [] },
  devid: { type: String, required: true },
  pluginId: { type: String, default: 'sysop' },
  isLocal: { type: Boolean, default: false },
  // 插件声明的写 op：这些调用走 plugin_call_write，由 relay 校验 device.plugin.write
  writeOps: { type: Array, default: () => [] },
  canWrite: { type: Boolean, default: true },
  // 插件未加载时不去调用 op（只会得到一串「未加载」错误），只渲染静态结构
  available: { type: Boolean, default: true },
})
const emit = defineEmits(['refresh'])

const state = reactive({})

function st(c) {
  const key = cardKey(c)
  if (!state[key]) state[key] = { data: null, err: '', loading: false, saving: false, form: {}, page: 1, sort: null }
  return state[key]
}
function cardKey(c) { return c.id || c.title || c.type || 'card' }

function call(op, params) {
  const sysop = props.writeOps.includes(op) ? 'plugin_call_write' : 'plugin_call'
  return Api.post('/api/v1/agents/' + encodeURIComponent(props.devid) + '/plugin',
    { op: sysop, params: Object.assign({ id: props.pluginId, op }, params || {}) })
}

function resolveVal(v, row) {
  if (typeof v !== 'string') return v
  if (v === '$devid') return props.devid
  if (v === '$isLocal') return props.isLocal
  if (v.startsWith('$row.')) return row ? row[v.slice(5)] : undefined
  return v
}
function resolve(obj, row, form) {
  const out = {}
  for (const k of Object.keys(obj || {})) {
    const v = obj[k]
    if (typeof v === 'string' && v.startsWith('$form.')) out[k] = form ? form[v.slice(6)] : undefined
    else out[k] = resolveVal(v, row)
  }
  return out
}

function vget(obj, path) {
  if (!obj || !path) return ''
  let cur = obj
  for (const part of String(path).split('.')) {
    if (cur == null) return ''
    cur = cur[part]
  }
  return cur
}

function bytes(n) {
  const v = Number(n) || 0
  if (v < 1024) return v + ' B'
  if (v < 1024 * 1024) return (v / 1024).toFixed(1) + ' KB'
  if (v < 1024 * 1024 * 1024) return (v / 1024 / 1024).toFixed(1) + ' MB'
  return (v / 1024 / 1024 / 1024).toFixed(2) + ' GB'
}
function fmt(v, format, col) {
  if (v === null || v === undefined || v === '') return '—'
  if (format === 'bytes') return bytes(v)
  if (format === 'time_ms') return new Date(Number(v)).toLocaleString()
  if (format === 'bool') return v ? '是' : '否'
  if (format === 'percent') return (Number(v) || 0).toFixed(1) + '%'
  // 采集接口里的内存/容量字段多是 KB，直接按字节显示会差三个数量级
  if (format === 'kbytes') return bytes((Number(v) || 0) * 1024)
  if (format === 'duration') {
    let sec = Math.max(0, Number(v) || 0)
    const d = Math.floor(sec / 86400); sec %= 86400
    const h = Math.floor(sec / 3600); sec %= 3600
    const m = Math.floor(sec / 60)
    if (d) return d + ' 天 ' + h + ' 小时'
    if (h) return h + ' 小时 ' + m + ' 分'
    return m + ' 分'
  }
  if (format === 'tag') {
    if (typeof v === 'boolean') return v ? '是' : '否'
    if (v === 'yes' || v === 1) return '是'
    if (v === 'no' || v === 0) return '否'
    return String(v)
  }
  if (col && col.map && col.map[v] !== undefined) return col.map[v]
  return String(v)
}
function tagType(v) {
  if (v === true || v === 1 || v === 'yes') return 'success'
  if (v === false || v === 0 || v === 'no') return 'info'
  return ''
}
function textOf(c) {
  const d = st(c).data
  if (!d) return ''
  if (c.key) return String(vget(d, c.key) || '')
  return typeof d === 'string' ? d : JSON.stringify(d, null, 2)
}
function rows(c) {
  const d = st(c).data
  const arr = c.data_path ? vget(d, c.data_path) : d
  return Array.isArray(arr) ? arr : []
}
function pageSize(c) { return Number(c.page_size) || 20 }
function pageRows(c) {
  const s = st(c)
  let arr = rows(c).slice()
  if (s.sort) {
    const { prop, order } = s.sort
    arr.sort((a, b) => {
      const x = a[prop], y = b[prop]
      if (typeof x === 'number' && typeof y === 'number') return order === 'ascending' ? x - y : y - x
      return order === 'ascending'
        ? String(x).localeCompare(String(y))
        : String(y).localeCompare(String(x))
    })
  }
  if (!c.page_size) return arr
  const start = (s.page - 1) * pageSize(c)
  return arr.slice(start, start + pageSize(c))
}
function onSort(c, e) {
  st(c).sort = e && e.order ? { prop: e.prop, order: e.order } : null
}
function visibleFields(c) {
  const f = st(c).form || {}
  return (c.fields || []).filter((x) => {
    if (!x.show_if) return true
    return String(f[x.show_if.field]) === String(x.show_if.equals)
  })
}
function optionsOf(c, f) {
  if (f.options) return f.options
  if (f.options_from) {
    const arr = vget(st(c).data, f.options_from) || []
    return arr.map((x) => ({ label: x.label || x.name || x, value: x.value !== undefined ? x.value : (x.id !== undefined ? x.id : x) }))
  }
  return []
}
function visibleActions(c, row) {
  return (c.actions || []).filter((a) => !a.when || String(row[a.when.field]) === String(a.when.equals))
}
function formInvalid(c) {
  const f = st(c).form
  return (c.fields || []).some((x) => x.required && visibleFields(c).includes(x) &&
    (f[x.key] === undefined || f[x.key] === null || String(f[x.key]).trim() === ''))
}

async function loadCard(c) {
  if (!c.load || !props.available) return
  const s = st(c)
  s.loading = true
  s.err = ''
  try {
    const r = await call(c.load, resolve(c.params))
    if (!r || r.ok !== true) {
      s.err = (r && r.error) || '加载失败'
      s.data = null
      return
    }
    s.data = r.data || {}
    for (const f of c.fields || []) {
      if (s.form[f.key] === undefined) s.form[f.key] = f.default !== undefined ? f.default : ''
    }
  } catch (e) {
    s.err = e.message || String(e)
  } finally {
    s.loading = false
  }
}

async function runAction(c, a, row) {
  const s = st(c)
  if (a.confirm) {
    try {
      await ElMessageBox.confirm(a.confirm, a.label || '确认操作', { type: 'warning' })
    } catch (e) {
      return
    }
  }
  s.saving = true
  s.err = ''
  try {
    const r = await call(a.op, resolve(a.params, row, s.form))
    if (!r || r.ok !== true) {
      s.err = (r && r.error) || '操作失败'
      ElMessage.error(s.err)
      return
    }
    ElMessage.success(a.success || '已完成')
    await loadCard(c)
    emit('refresh')
  } catch (e) {
    s.err = e.message || String(e)
    ElMessage.error(s.err)
  } finally {
    s.saving = false
  }
}

async function submitForm(c) {
  const s = st(c)
  const params = {}
  for (const f of visibleFields(c)) {
    if (s.form[f.key] !== undefined && s.form[f.key] !== '') params[f.key] = s.form[f.key]
  }
  Object.assign(params, resolve(c.params, null, s.form))
  if (c.confirm) {
    try {
      await ElMessageBox.confirm(c.confirm, c.submit_text || '确认提交', { type: 'warning' })
    } catch (e) {
      return
    }
  }
  s.saving = true
  s.err = ''
  try {
    const r = await call(c.submit, params)
    if (!r || r.ok !== true) {
      s.err = (r && r.error) || '提交失败'
      ElMessage.error(s.err)
      return
    }
    ElMessage.success(c.success || '已保存')
    emit('refresh')
    for (const card of props.cards) {
      if (card !== c) loadCard(card)
    }
  } catch (e) {
    s.err = e.message || String(e)
    ElMessage.error(s.err)
  } finally {
    s.saving = false
  }
}

onMounted(() => props.cards.forEach(loadCard))
watch(() => props.cards, (v) => (v || []).forEach(loadCard))
watch(() => props.available, (on) => { if (on) props.cards.forEach(loadCard) })
</script>

<style scoped>
.plg-cards { display: flex; flex-direction: column; gap: 12px; }
.plg-card { border: 1px solid var(--el-border-color-light); border-radius: 8px; padding: 12px 14px; background: var(--el-bg-color); }
.plg-card-h { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; }
.plg-card-t { font-weight: 600; }
.plg-sub { color: var(--el-text-color-secondary); font-size: 12px; }
.spacer { flex: 1; }
.plg-table { width: 100%; }
.plg-pager { display: flex; justify-content: flex-end; margin-top: 8px; }
.plg-form { max-width: 620px; }
.plg-field { width: 100%; }
.plg-form-acts { padding-left: 96px; }
.plg-hint { color: var(--el-text-color-secondary); font-size: 12px; line-height: 1.5; }
.plg-meta { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; margin-bottom: 6px; }
.plg-pre { margin: 0; padding: 10px; background: var(--el-fill-color-light); border-radius: 6px; font-size: 12px; line-height: 1.5; white-space: pre-wrap; word-break: break-all; max-height: 460px; overflow: auto; }
.plg-actions { display: flex; flex-wrap: wrap; gap: 8px; }
.mono { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; }
</style>

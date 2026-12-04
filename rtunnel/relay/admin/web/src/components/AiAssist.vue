<template>
  <!-- 提示词库里把这张表关掉时，入口整个不出现 -->
  <template v-if="!hidden">
  <!-- 字段级：贴着输入框出气泡；整表：从右侧抽屉展开，避免压住正在填的表单 -->
  <el-popover v-if="mode === 'field'" v-model:visible="visible" placement="bottom-end" :width="360"
              trigger="click" popper-class="ai-assist-popper">
    <template #reference>
      <el-button circle size="small" class="ai-dot" :title="title || 'AI 建议'">
        <span class="ai-star">✦</span>
      </el-button>
    </template>
    <AiAssistBody :title="fieldLabel" :result="result" :error="error" :loading="loading"
                  :intent="intent" :chips="focus ? [] : chips" :fields="defs" :values="values" :focus="focus"
                  @update:intent="intent = $event" @ask="ask" @apply="apply" @pick="pick" />
  </el-popover>

  <template v-else>
    <el-button size="small" class="ai-form-btn" @click="openForm">
      <span class="ai-star">✦</span> 帮我填完整张表
    </el-button>
    <el-drawer v-model="visible" :size="420" :with-header="false" append-to-body
               class="ai-assist-drawer">
      <AiAssistBody :title="title || '整张表'" closable :result="result" :error="error" :loading="loading"
                    :intent="intent" :chips="focus ? [] : chips" :fields="defs" :values="values"
                    @update:intent="intent = $event" @ask="ask" @apply="apply" @pick="pick"
                    @close="visible = false" />
    </el-drawer>
  </template>
  </template>
</template>

<script setup>
import { computed, onMounted, ref, watch } from 'vue'
import { Api } from '@/shared/api'
import AiAssistBody from '@/components/AiAssistBody.vue'
import { rememberAssist } from '@/shared/ai-assist'

defineOptions({ name: 'AiAssist' })

const props = defineProps({
  // formKey = 页面路由 + 表单 id，例如 sysop.network.net_static。
  // 提示词、字段标签、示例句子都在提示词库（/api/v1/ai/forms）里，页面不再抄一份。
  formKey: { type: String, required: true },
  // field：输入框右侧的 ✦；form：整张表一次生成
  mode: { type: String, default: 'field' },
  devid: { type: String, default: '' },
  // 当前表单的值与页面已取到的上下文（接口、路由、邻居表等）
  values: { type: Object, default: () => ({}) },
  context: { type: Object, default: () => ({}) },
  focus: { type: String, default: '' },
  // 页面上的字段名和库里不一致时才需要补一份；默认以库里的定义为准
  fields: { type: Array, default: () => [] },
})
const emit = defineEmits(['apply'])

const visible = ref(false)
const intent = ref('')
const loading = ref(false)
const error = ref('')
const result = ref(null)
// 服务端给的建议 id：点「填入」时回执一次，用来算采纳率
const suggestionId = ref(0)

// 提示词是慢变数据：整个会话取一次就够，同一张表上的多个 ✦ 共用一份
// （pending 去重：一张表上 5 个 ✦ 同时挂载时只发一次请求）
const metaCache = new Map()
const metaPending = new Map()
const meta = ref(null)
const hidden = ref(false)

const defs = computed(() => {
  const fromDb = (meta.value && meta.value.fields) || []
  if (!props.fields.length) return fromDb
  // 页面给的字段优先（可能带动态 required/hint），库里缺的补进来
  const out = props.fields.slice()
  for (const f of fromDb) {
    if (!out.some((x) => x.key === f.key)) out.push(f)
  }
  return out
})
const title = computed(() => (meta.value && meta.value.title) || '')
const chips = computed(() => (meta.value && meta.value.chips) || [])

const fieldLabel = computed(() => {
  const f = defs.value.find((x) => x.key === props.focus)
  return (f && f.label) || title.value || '建议'
})

async function loadMeta() {
  if (metaCache.has(props.formKey)) {
    meta.value = metaCache.get(props.formKey)
    hidden.value = meta.value.enabled === false
    return
  }
  try {
    let p = metaPending.get(props.formKey)
    if (!p) {
      p = Api.get('/api/v1/ai/forms/' + encodeURIComponent(props.formKey))
        .then((r) => (r && r.data) || {})
        // 没登记的 key 也能用：走通用提示词，字段由页面给
        .catch(() => ({}))
        .finally(() => metaPending.delete(props.formKey))
      metaPending.set(props.formKey, p)
    }
    meta.value = await p
  } catch (e) {
    meta.value = {}
  }
  metaCache.set(props.formKey, meta.value)
  hidden.value = meta.value.enabled === false
}

onMounted(loadMeta)
// 同一张弹窗在「静态 / DHCP」之间切换时 formKey 会变，提示词要跟着换
watch(() => props.formKey, () => {
  result.value = null
  error.value = ''
  suggestionId.value = 0
  loadMeta()
})

// 同一个表单里点几次 ✦ 很常见；同输入直接复用，别每次都打一次模型。
const cache = new Map()
const CACHE_MAX = 24

function cacheKey() {
  return JSON.stringify({
    k: props.formKey,
    f: props.focus,
    v: props.values,
    // 字段和上下文都参与：同一张表的字段是动态给的时候（nmap 各场景共用一个 key），
    // 只看 values 会把「主机发现」的建议拿给「端口扫描」用
    d: props.fields,
    c: props.context,
    i: intent.value.trim(),
  })
}

// 预设议题：点了就用这句话直接生成，不用再点一次「生成建议」
function pick(c) {
  intent.value = c
  result.value = null
  error.value = ''
  ask()
}

async function openForm() {
  await loadMeta()
  visible.value = true
}

async function ask(force = false) {
  if (loading.value) return
  error.value = ''
  const key = cacheKey()
  if (!force && cache.has(key)) {
    const hit = cache.get(key)
    result.value = hit.data
    suggestionId.value = hit.id
    return
  }
  loading.value = true
  try {
    const r = await Api.post('/api/v1/ai/assist', {
      form_key: props.formKey,
      devid: props.devid,
      intent: intent.value.trim(),
      focus: props.focus || '',
      fields: defs.value,
      values: props.values,
      context: props.context,
    })
    const data = (r && r.data) || null
    if (!data || !data.fields || !Object.keys(data.fields).length) {
      error.value = '模型没有给出可用建议，换个说法再试'
      return
    }
    const id = (r && r.id) || 0
    result.value = data
    suggestionId.value = id
    if (cache.size >= CACHE_MAX) cache.delete(cache.keys().next().value)
    cache.set(key, { data, id })
  } catch (e) {
    error.value = e.message || String(e)
  } finally {
    loading.value = false
  }
}

function apply(idx = 0) {
  if (!result.value) return
  const data = result.value
  const list = (data.options && data.options.length) ? data.options : [data]
  const o = list[idx] || list[0]
  if (!o || !o.fields) return
  let payload = {
    summary: o.summary || data.summary || '',
    fields: { ...o.fields },
    reasons: { ...(o.reasons || {}) },
    missing: [...(o.missing || [])],
    warnings: [...(o.warnings || [])],
    risk: o.risk || 'normal',
  }
  // 字段级只交这一个字段，页面上的其它输入框保持原样
  if (props.focus && payload.fields[props.focus] !== undefined) {
    payload = {
      ...payload,
      fields: { [props.focus]: payload.fields[props.focus] },
      reasons: { [props.focus]: payload.reasons[props.focus] || '' },
    }
  }
  emit('apply', payload)
  // 记下拿到的建议，提交时才能算出哪几个字段被用户改过（改后编辑率）
  rememberAssist(props.formKey, suggestionId.value, payload.fields)
  visible.value = false
  // 采纳回执失败不影响填表，静默即可
  if (suggestionId.value) {
    Api.post('/api/v1/ai/assist/adopt', { id: suggestionId.value }).catch(() => {})
  }
}
</script>

<style scoped>
.ai-dot.el-button {
  width: 22px;
  height: 22px;
  min-width: 22px;
  padding: 0;
  border-color: #d9dffb;
  background: linear-gradient(135deg, #eef2ff, #f8efff);
  color: #6b5cff;
}
.ai-dot.el-button:hover { border-color: #b9c4ff; color: #5b4bdd; }
.ai-dot :deep(span) { font-size: 12px; line-height: 1; }

.ai-form-btn.el-button {
  border-color: #c9d2ff;
  color: #5b4bdd;
  background: linear-gradient(135deg, #f3f6ff 0%, #fbf2ff 100%);
}
.ai-star { color: #6b5cff; }
</style>

<template>
  <!-- 字段级：贴着输入框出气泡；整表：从右侧抽屉展开，避免压住正在填的表单 -->
  <el-popover v-if="mode === 'field'" v-model:visible="visible" placement="bottom-end" :width="360"
              trigger="click" popper-class="ai-assist-popper">
    <template #reference>
      <el-button circle size="small" class="ai-dot" title="AI 建议">
        <span class="ai-star">✦</span>
      </el-button>
    </template>
    <AiAssistBody :title="fieldLabel" :result="result" :error="error" :loading="loading"
                  :intent="intent" :chips="chips" :fields="fields" :values="values" :focus="focus"
                  @update:intent="intent = $event" @ask="ask" @apply="apply" />
  </el-popover>

  <template v-else>
    <el-button size="small" class="ai-form-btn" @click="visible = true">
      <span class="ai-star">✦</span> 帮我填完整张表
    </el-button>
    <el-drawer v-model="visible" :size="420" :with-header="false" append-to-body
               class="ai-assist-drawer">
      <AiAssistBody title="整张表" closable :result="result" :error="error" :loading="loading"
                    :intent="intent" :chips="chips" :fields="fields" :values="values"
                    @update:intent="intent = $event" @ask="ask" @apply="apply"
                    @close="visible = false" />
    </el-drawer>
  </template>
</template>

<script setup>
import { computed, ref } from 'vue'
import { Api } from '@/shared/api'
import AiAssistBody from '@/components/AiAssistBody.vue'

defineOptions({ name: 'AiAssist' })

const props = defineProps({
  // field：输入框右侧的 ✦；form：整张表一次生成
  mode: { type: String, default: 'field' },
  devid: { type: String, default: '' },
  page: { type: String, required: true },
  action: { type: String, required: true },
  fields: { type: Array, required: true },
  values: { type: Object, default: () => ({}) },
  context: { type: Object, default: () => ({}) },
  focus: { type: String, default: '' },
})
const emit = defineEmits(['apply'])

const visible = ref(false)
const intent = ref('')
const loading = ref(false)
const error = ref('')
const result = ref(null)

// 同一个表单里点几次 ✦ 很常见；同输入直接复用，别每次都打一次模型。
const cache = new Map()
const CACHE_MAX = 24

const fieldLabel = computed(() => {
  const f = props.fields.find((x) => x.key === props.focus)
  return (f && f.label) || '建议'
})

const chips = computed(() => {
  const map = {
    cidr: ['同网段找个没被占用的地址', '避开 DHCP 池'],
    gateway: ['按同网段惯例给网关', '不要默认网关'],
    dns: ['用设备现在在用的 DNS', '换成公共 DNS'],
    rollback: ['这条不是管理通道，缩短窗口', '关掉回滚'],
  }
  if (props.focus) return map[props.focus] || []
  return ['按当前接口给一套能用的配置']
})

function cacheKey() {
  return JSON.stringify({
    a: props.action,
    f: props.focus,
    v: props.values,
    i: intent.value.trim(),
  })
}

async function ask(force = false) {
  if (loading.value) return
  error.value = ''
  const key = cacheKey()
  if (!force && cache.has(key)) {
    result.value = cache.get(key)
    return
  }
  loading.value = true
  try {
    const r = await Api.post('/api/v1/ai/assist', {
      page: props.page,
      action: props.action,
      devid: props.devid,
      intent: intent.value.trim(),
      focus: props.focus || '',
      fields: props.fields,
      values: props.values,
      context: props.context,
    })
    const data = (r && r.data) || null
    if (!data || !data.fields || !Object.keys(data.fields).length) {
      error.value = '模型没有给出可用建议，换个说法再试'
      return
    }
    result.value = data
    if (cache.size >= CACHE_MAX) cache.delete(cache.keys().next().value)
    cache.set(key, data)
  } catch (e) {
    error.value = e.message || String(e)
  } finally {
    loading.value = false
  }
}

function apply() {
  if (!result.value) return
  const data = result.value
  // 字段级只交这一个字段，页面上的其它输入框保持原样
  if (props.focus && data.fields && data.fields[props.focus] !== undefined) {
    emit('apply', {
      ...data,
      fields: { [props.focus]: data.fields[props.focus] },
      reasons: { [props.focus]: (data.reasons || {})[props.focus] || '' },
    })
  } else {
    emit('apply', data)
  }
  visible.value = false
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

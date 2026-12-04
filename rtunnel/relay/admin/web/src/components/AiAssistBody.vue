<template>
  <div class="aa">
    <div class="aa-h">
      <span class="ai-star">✦</span>
      <b>{{ title }}</b>
      <span class="spacer" />
      <el-button v-if="closable" link class="aa-x" @click="$emit('close')">✕</el-button>
      <span v-else class="aa-note">只给建议，不提交</span>
    </div>

    <!-- 预设议题：打开就有，来自提示词库的 chips；点一条直接生成，不用自己组织语言 -->
    <div v-if="chips.length" class="aa-chips">
      <el-button v-for="c in chips" :key="c" size="small" round
                 :type="intent === c ? 'primary' : ''"
                 @click="$emit('pick', c)">{{ c }}</el-button>
    </div>

    <template v-if="!result">
      <div class="aa-hint">也可以自己说一句；AI 会读当前接口、路由和已填的值。</div>
      <el-input :model-value="intent" placeholder="例如：同网段找个没被占用的地址" clearable
                @update:model-value="$emit('update:intent', $event)" @keyup.enter="$emit('ask')" />
      <div class="aa-f">
        <span class="aa-note">可留空，让 AI 自己判断</span>
        <span class="spacer" />
        <el-button type="primary" size="small" :loading="loading" @click="$emit('ask')">生成建议</el-button>
      </div>
    </template>

    <template v-else>
      <div v-if="result.summary" class="aa-summary">{{ result.summary }}</div>
      <el-alert v-if="warnText" type="warning" :closable="false" show-icon :title="warnText" />
      <div v-for="row in rows" :key="row.key" class="aa-row">
        <div class="aa-row-h">
          <span class="aa-label">{{ row.label }}</span>
          <span v-if="row.old" class="aa-old mono">{{ row.old }}</span>
          <span v-if="row.old" class="aa-arrow">→</span>
          <span class="aa-new mono">{{ row.new }}</span>
        </div>
        <div v-if="row.reason" class="aa-reason">{{ row.reason }}</div>
      </div>
      <div v-if="missingLabels.length" class="aa-miss">未填：{{ missingLabels.join('、') }}</div>
      <div class="aa-f">
        <el-button type="primary" size="small" @click="$emit('apply')">填入</el-button>
        <el-button size="small" :loading="loading" @click="$emit('ask', true)">换一个</el-button>
        <span class="spacer" />
        <span class="aa-note">填入后仍要按表单上的按钮提交</span>
      </div>
    </template>

    <el-alert v-if="error" type="error" :closable="false" show-icon :title="error" class="aa-err" />
  </div>
</template>

<script setup>
import { computed } from 'vue'

defineOptions({ name: 'AiAssistBody' })

const props = defineProps({
  title: { type: String, default: '建议' },
  closable: { type: Boolean, default: false },
  result: { type: Object, default: null },
  error: { type: String, default: '' },
  loading: { type: Boolean, default: false },
  intent: { type: String, default: '' },
  chips: { type: Array, default: () => [] },
  fields: { type: Array, default: () => [] },
  values: { type: Object, default: () => ({}) },
  focus: { type: String, default: '' },
})
defineEmits(['update:intent', 'ask', 'apply', 'close', 'pick'])

const warnText = computed(() => ((props.result && props.result.warnings) || []).join('；'))

const rows = computed(() => {
  if (!props.result) return []
  // 字段级只渲染 focus 指向的那一项：服务端已经收窄过，这里再兜一层，避免误改整表
  const list = props.focus ? props.fields.filter((f) => f.key === props.focus) : props.fields
  const out = []
  for (const f of list) {
    const v = props.result.fields && props.result.fields[f.key]
    if (v === undefined || v === null || v === '') continue
    const old = props.values[f.key]
    out.push({
      key: f.key,
      label: f.label,
      old: old === undefined || old === null ? '' : String(old),
      new: String(v),
      reason: (props.result.reasons || {})[f.key] || '',
    })
  }
  return out
})

const missingLabels = computed(() => {
  const miss = (props.result && props.result.missing) || []
  return miss.map((k) => (props.fields.find((f) => f.key === k) || {}).label || k)
})
</script>

<style scoped>
.aa { font-size: 13px; color: var(--el-text-color-primary); }
.aa-h { display: flex; align-items: center; gap: 6px; margin-bottom: 8px; }
.aa-hint { font-size: 12px; color: var(--el-text-color-secondary); line-height: 1.6; margin-bottom: 8px; }
.aa-chips { display: flex; flex-wrap: wrap; gap: 6px; margin-bottom: 10px; }
.aa-chips .el-button { margin-left: 0; }
.aa-f { display: flex; align-items: center; gap: 8px; margin-top: 10px; }
.aa-note { font-size: 12px; color: var(--el-text-color-secondary); }
.aa-summary { font-size: 13px; line-height: 1.6; margin-bottom: 8px; }
.aa-row { border-top: 1px solid var(--el-border-color-lighter); padding-top: 8px; margin-top: 8px; }
.aa-row-h { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.aa-label { color: var(--el-text-color-secondary); font-size: 12px; }
.aa-old { color: var(--el-text-color-placeholder); text-decoration: line-through; }
.aa-arrow { color: var(--el-text-color-placeholder); }
.aa-new { font-weight: 600; }
.aa-reason { font-size: 12px; color: var(--el-text-color-regular); line-height: 1.6; margin-top: 3px; }
.aa-miss { margin-top: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.aa-err { margin-top: 8px; }
.aa-x { margin-left: 2px; }
.ai-star { color: #6b5cff; }
.spacer { flex: 1; }
</style>

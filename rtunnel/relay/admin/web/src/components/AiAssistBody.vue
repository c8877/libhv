<template>
  <div class="aa">
    <div class="aa-h">
      <span class="ai-star">✦</span>
      <b>{{ title }}</b>
      <span class="spacer" />
      <el-button v-if="closable" link class="aa-x" @click="$emit('close')">✕</el-button>
      <span v-else class="aa-note">只给建议，不提交</span>
    </div>

    <template v-if="!result">
      <div class="aa-hint">说一句你想要的结果；AI 会读当前接口、路由和已填的值。</div>
      <div v-if="chips.length" class="aa-chips">
        <el-button v-for="c in chips" :key="c" size="small" round @click="$emit('update:intent', c)">{{ c }}</el-button>
      </div>
      <el-input :model-value="intent" placeholder="例如：同网段找个没被占用的地址" clearable
                @update:model-value="$emit('update:intent', $event)" @keyup.enter="$emit('ask')" />
      <div class="aa-f">
        <span class="aa-note">可留空，让 AI 自己判断</span>
        <span class="spacer" />
        <el-button type="primary" size="small" :loading="loading" @click="$emit('ask')">生成建议</el-button>
      </div>
    </template>

    <!-- 单字段：10 个候选值，按评分从高到低排；点一行选中，再点「填入」 -->
    <template v-else-if="fieldMode">
      <div v-if="result.summary" class="aa-summary">{{ result.summary }}</div>
      <el-radio-group v-model="pick" class="aa-cands">
        <el-radio v-for="(o, i) in options" :key="i" :value="i" class="aa-cand">
          <span class="aa-cand-h">
            <span class="aa-score">{{ o.score }}</span>
            <span class="aa-cand-v mono">{{ (o.fields || {})[focus] }}</span>
          </span>
          <span v-if="(o.reasons || {})[focus]" class="aa-reason">{{ (o.reasons || {})[focus] }}</span>
          <span v-if="(o.warnings || []).length" class="aa-warn">{{ (o.warnings || []).join('；') }}</span>
        </el-radio>
      </el-radio-group>
      <div class="aa-f">
        <el-button type="primary" size="small" :disabled="!options.length" @click="$emit('apply', pick)">填入</el-button>
        <el-button size="small" :loading="loading" @click="$emit('ask', true)">重新生成</el-button>
        <span class="spacer" />
        <span class="aa-note">选一个再填入；填入后仍要提交</span>
      </div>
    </template>

    <!-- 整表：8 个完整方案，一次只展开一个，每个方案都能单独填入 -->
    <template v-else>
      <div v-if="result.summary" class="aa-summary">{{ result.summary }}</div>
      <el-collapse v-model="open" accordion class="aa-plans">
        <el-collapse-item v-for="(o, i) in options" :key="i" :name="String(i)">
          <template #title>
            <span class="aa-plan-h">
              <span class="aa-score">{{ o.score }}</span>
              <span class="aa-plan-t">{{ o.summary || ('方案 ' + (i + 1)) }}</span>
              <el-tag v-if="o.risk === 'high'" size="small" type="danger">风险高</el-tag>
              <el-tag v-else-if="o.risk === 'warn'" size="small" type="warning">需确认</el-tag>
            </span>
          </template>
          <div class="aa-plan-body">
            <div v-for="row in rowsOf(o)" :key="row.key" class="aa-row">
              <div class="aa-row-h">
                <span class="aa-label">{{ row.label }}</span>
                <span v-if="row.old" class="aa-old mono">{{ row.old }}</span>
                <span v-if="row.old" class="aa-arrow">→</span>
                <span class="aa-new mono">{{ row.new }}</span>
              </div>
              <div v-if="row.reason" class="aa-reason">{{ row.reason }}</div>
            </div>
            <div v-if="missingOf(o).length" class="aa-miss">
              未填：{{ missingOf(o).join('、') }}
            </div>
            <el-alert v-if="warnOf(o)" type="warning" :closable="false" show-icon :title="warnOf(o)" />
            <div class="aa-f">
              <el-button type="primary" size="small" @click="$emit('apply', i)">填入这个方案</el-button>
            </div>
          </div>
        </el-collapse-item>
      </el-collapse>
      <div class="aa-f">
        <el-button size="small" :loading="loading" @click="$emit('ask', true)">换一批方案</el-button>
        <span class="spacer" />
        <span class="aa-note">填入后仍要按表单上的按钮提交</span>
      </div>
    </template>

    <el-alert v-if="error" type="error" :closable="false" show-icon :title="error" class="aa-err" />
  </div>
</template>

<script setup>
import { computed, ref, watch } from 'vue'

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
defineEmits(['update:intent', 'ask', 'apply', 'close'])

const fieldMode = computed(() => !!props.focus)
const pick = ref(0)
const open = ref('0')

// 服务端已经按 score 排好；没有 options 的老响应也兼容成一条
const options = computed(() => {
  const r = props.result
  if (!r) return []
  return (r.options && r.options.length) ? r.options : [r]
})

watch(() => props.result, () => {
  pick.value = 0
  open.value = '0'
})

function labelOf(key) {
  const f = props.fields.find((x) => x.key === key)
  return (f && f.label) || key
}

function rowsOf(opt) {
  const list = fieldMode.value ? props.fields.filter((f) => f.key === props.focus) : props.fields
  const out = []
  for (const f of list) {
    const v = opt.fields && opt.fields[f.key]
    if (v === undefined || v === null || v === '') continue
    const old = props.values[f.key]
    out.push({
      key: f.key,
      label: f.label,
      old: old === undefined || old === null ? '' : String(old),
      new: String(v),
      reason: (opt.reasons || {})[f.key] || '',
    })
  }
  return out
}

function missingOf(opt) {
  return (opt.missing || []).map(labelOf)
}

function warnOf(opt) {
  return (opt.warnings || []).join('；')
}
</script>

<style scoped>
.aa { font-size: 13px; color: var(--el-text-color-primary); }
.aa-h { display: flex; align-items: center; gap: 6px; margin-bottom: 8px; }
.aa-hint { font-size: 12px; color: var(--el-text-color-secondary); line-height: 1.6; margin-bottom: 8px; }
.aa-chips { display: flex; flex-wrap: wrap; gap: 6px; margin-bottom: 8px; }
.aa-f { display: flex; align-items: center; gap: 8px; margin-top: 10px; }
.aa-note { font-size: 12px; color: var(--el-text-color-secondary); }
.aa-summary { font-size: 13px; line-height: 1.6; margin-bottom: 8px; }
.aa-row { border-top: 1px solid var(--el-border-color-lighter); padding-top: 8px; margin-top: 8px; }
.aa-row-h { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.aa-label { color: var(--el-text-color-secondary); font-size: 12px; }
.aa-old { color: var(--el-text-color-placeholder); text-decoration: line-through; }
.aa-arrow { color: var(--el-text-color-placeholder); }
.aa-new { font-weight: 600; }
.aa-reason { font-size: 12px; color: var(--el-text-color-regular); line-height: 1.6; margin-top: 3px; display: block; }
.aa-warn { font-size: 12px; color: var(--el-color-warning); line-height: 1.6; display: block; }
.aa-err { margin-top: 8px; }
.aa-x { margin-left: 2px; }
.ai-star { color: #6b5cff; }
.spacer { flex: 1; }

.aa-score {
  display: inline-flex; align-items: center; justify-content: center;
  min-width: 22px; height: 20px; padding: 0 5px; border-radius: 10px;
  background: #eef2ff; color: #5b4bdd; font-weight: 700; font-size: 12px;
}
.aa-cands { display: flex; flex-direction: column; gap: 6px; width: 100%; }
.aa-cand { height: auto; align-items: flex-start; margin-right: 0; padding: 6px 8px; border-radius: 6px; }
.aa-cand :deep(.el-radio__label) { display: block; width: 100%; white-space: normal; line-height: 1.5; }
.aa-cand-h { display: flex; align-items: center; gap: 8px; }
.aa-cand-v { font-weight: 600; word-break: break-all; }
.aa-plans { border-top: none; }
.aa-plan-h { display: flex; align-items: center; gap: 8px; min-width: 0; }
.aa-plan-t { flex: 1; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.aa-plan-body { padding-bottom: 4px; }
.aa-miss { margin-top: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.aa-miss + .el-alert { margin-top: 8px; }
</style>

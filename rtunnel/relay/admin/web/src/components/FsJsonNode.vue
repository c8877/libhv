<template>
  <div class="fjn">
    <div class="fjr" tabindex="0" @click="toggle" @keydown.enter.prevent="toggle" @keydown.space.prevent="toggle">
      <span class="fjc">{{ caret }}</span>
      <span class="fjt">
        <template v-if="nodeKey !== null">
          <span :class="isIndex ? 'fji' : 'fjk'">{{ keyText }}</span>: 
        </template>
        <span v-if="container" class="fjm">{{ containerText }}</span>
        <span v-else :class="valClass">{{ valText }}</span>
      </span>
    </div>
    <div v-if="container && !empty && open" class="fjchild">
      <FsJsonNode
        v-for="ch in children"
        :key="String(ch.key)"
        :node-key="ch.key"
        :value="ch.value"
        :is-index="ch.isIndex"
        :depth="depth + 1"
        :expand-depth="expandDepth"
        :budget="budget"
      />
      <div v-if="more > 0" class="fjr">
        <span class="fjc"></span>
        <span class="fjt fjm">… 已达显示上限，剩余 {{ more }} 项未显示</span>
      </div>
    </div>
  </div>
</template>

<script setup>
import { computed, ref } from 'vue'

const props = defineProps({
  nodeKey: { type: null, default: null },
  value: { type: null, required: true },
  depth: { type: Number, default: 0 },
  expandDepth: { type: Number, default: 2 },
  isIndex: { type: Boolean, default: false },
  budget: { type: Object, required: true },
})

const type = computed(() => {
  if (props.value === null) return 'null'
  if (Array.isArray(props.value)) return 'array'
  return typeof props.value
})
const container = computed(() => type.value === 'object' || type.value === 'array')
const keys = computed(() => (type.value === 'array' ? null : Object.keys(props.value || {})))
const count = computed(() => (type.value === 'array' ? (props.value ? props.value.length : 0) : keys.value.length))
const empty = computed(() => container.value && count.value === 0)
const open = ref(container.value && !empty.value && props.depth < props.expandDepth)
const children = ref([])
const more = ref(0)

function build() {
  if (children.value.length || more.value) return
  const list = []
  if (type.value === 'array') {
    for (let i = 0; i < count.value; i++) {
      if (props.budget.used >= props.budget.max) {
        more.value = count.value - i
        break
      }
      props.budget.used++
      list.push({ key: i, value: props.value[i], isIndex: true })
    }
  }
  else {
    const ks = keys.value
    for (let i = 0; i < ks.length; i++) {
      if (props.budget.used >= props.budget.max) {
        more.value = ks.length - i
        break
      }
      props.budget.used++
      const k = ks[i]
      list.push({ key: k, value: props.value[k], isIndex: false })
    }
  }
  children.value = list
}

function toggle() {
  if (!container.value || empty.value) return
  if (!open.value) {
    build()
    open.value = true
  }
  else {
    open.value = false
  }
}

if (open.value) build()

const caret = computed(() => (container.value && !empty.value ? (open.value ? '▼' : '▶') : ''))
const keyText = computed(() => (props.isIndex ? String(props.nodeKey) : JSON.stringify(props.nodeKey)))
const containerText = computed(() => {
  if (empty.value) return type.value === 'array' ? '[]' : '{}'
  return type.value === 'array' ? '[' + count.value + ' 项]' : '{' + count.value + ' 项}'
})
const valText = computed(() => {
  if (type.value === 'string') return JSON.stringify(props.value)
  if (type.value === 'null') return 'null'
  return String(props.value)
})
const valClass = computed(() => ({ string: 'fjs', number: 'fjn', boolean: 'fjb' }[type.value] || 'fjz'))
</script>

<style scoped>
.fjn {
  min-width: 0;
}
.fjr {
  display: flex;
  align-items: flex-start;
  gap: 4px;
}
.fjc {
  width: 14px;
  flex: none;
  text-align: center;
  color: var(--el-text-color-secondary);
  cursor: pointer;
  user-select: none;
}
.fjt {
  min-width: 0;
  white-space: pre-wrap;
  word-break: break-word;
}
.fjk { color: #e45649; }
.fji { color: var(--el-text-color-secondary); }
.fjs { color: #50a14f; }
.fjn, .fjb { color: #986801; }
.fjz, .fjm { color: var(--el-text-color-secondary); }
.fjchild {
  padding-left: 14px;
  margin-left: 6px;
  border-left: 1px solid var(--el-border-color-lighter);
}
</style>

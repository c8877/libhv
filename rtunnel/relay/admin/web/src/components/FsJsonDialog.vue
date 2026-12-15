<template>
  <el-dialog
    :model-value="state.open"
    class="fs-json-dialog"
    width="min(820px, 94vw)"
    append-to-body
    @update:model-value="onVisible"
    @closed="onClosed"
  >
    <template #header>
      <span class="fs-json-title">{{ state.title }}</span>
    </template>
    <div class="fs-json-bar">
      <el-button size="small" @click="setMode(64, 20000)">展开全部</el-button>
      <el-button size="small" @click="setMode(1, 5000)">收起</el-button>
      <el-button size="small" @click="toSource">源码</el-button>
    </div>
    <div class="fs-json-body">
      <template v-if="parsed.error">
        <div class="fs-json-err">JSON 解析失败：{{ parsed.error }}</div>
        <div class="fs-json-tip">可点「源码」切换到文本模式查看。</div>
      </template>
      <FsJsonNode
        v-else
        :key="treeKey"
        :value="parsed.data"
        :depth="0"
        :node-key="null"
        :expand-depth="expandDepth"
        :budget="budget"
      />
    </div>
    <template #footer>
      <el-button @click="close">关闭</el-button>
    </template>
  </el-dialog>
</template>

<script setup>
import { computed, reactive, ref, watch } from 'vue'
import FsJsonNode from '@/components/FsJsonNode.vue'

const props = defineProps({
  state: { type: Object, required: true },
})

const expandDepth = ref(2)
const budget = reactive({ max: 5000, used: 0 })
const treeKey = ref(0)
let openSeq = 0

const parsed = computed(() => {
  try {
    return { data: JSON.parse(props.state.text) }
  }
  catch (e) {
    return { error: (e && e.message) || String(e) }
  }
})

function resetMode() {
  expandDepth.value = 2
  budget.max = 5000
  budget.used = 0
  treeKey.value++
}

watch(() => [props.state.open, props.state.seq], ([open]) => {
  if (open) {
    openSeq = props.state.seq
    resetMode()
  }
})

function setMode(depth, max) {
  expandDepth.value = depth
  budget.max = max
  budget.used = 0
  treeKey.value++
}

function onVisible(v) {
  if (!v) props.state.open = false
}

function close() {
  props.state.open = false
}

function onClosed() {
  if (props.state.open) return
  if (props.state.seq === openSeq && typeof props.state.onClose === 'function') {
    props.state.onClose()
  }
}

function toSource() {
  if (typeof props.state.onSource === 'function') props.state.onSource(props.state.text)
  else close()
}
</script>

<style scoped>
.fs-json-title {
  font-size: 13.5px;
  font-weight: 650;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.fs-json-bar {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  padding-bottom: 8px;
  border-bottom: 1px solid var(--el-border-color-lighter);
}
.fs-json-body {
  height: min(56vh, 520px);
  overflow: auto;
  padding: 10px 12px;
  background: var(--el-fill-color-light);
  border-radius: 6px;
  font-family: var(--mono, ui-monospace, SFMono-Regular, Menlo, monospace);
  font-size: 12.5px;
  line-height: 1.7;
}
.fs-json-err {
  color: var(--el-color-danger);
  white-space: pre-wrap;
}
.fs-json-tip {
  margin-top: 10px;
  color: var(--el-text-color-secondary);
}
</style>

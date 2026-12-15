<template>
  <el-dialog
    :model-value="state.open"
    class="fs-preview-dialog"
    width="min(820px, 94vw)"
    append-to-body
    @update:model-value="onVisible"
    @closed="onClosed"
  >
    <template #header>
      <span class="fs-pv-title">{{ state.title }}</span>
    </template>
    <div class="fs-pv">
      <img v-if="state.url" :src="state.url" :alt="state.alt || ''" />
    </div>
    <template #footer>
      <el-button @click="close">关闭</el-button>
    </template>
  </el-dialog>
</template>

<script setup>
import { watch } from 'vue'

const props = defineProps({
  state: { type: Object, required: true },
})
let openSeq = 0

watch(() => [props.state.open, props.state.seq], ([open]) => {
  if (open) openSeq = props.state.seq
})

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
</script>

<style scoped>
.fs-pv-title {
  font-size: 13.5px;
  font-weight: 650;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.fs-pv {
  min-height: 240px;
  max-height: 64vh;
  display: flex;
  align-items: center;
  justify-content: center;
  overflow: auto;
  background: var(--el-fill-color-light);
  border-radius: 6px;
  padding: 10px;
}
.fs-pv img {
  max-width: 100%;
  max-height: 60vh;
  object-fit: contain;
}
</style>

<template>
  <el-dialog
    :model-value="state.open"
    class="fs-editor-dialog"
    width="min(900px, 94vw)"
    append-to-body
    :close-on-click-modal="false"
    @update:model-value="onVisible"
    @closed="onClosed"
  >
    <template #header>
      <div class="fs-ed-head">
        <span class="fs-ed-title">{{ state.title }}</span>
        <el-button v-if="state.canTree" size="small" class="fs-ed-tree" @click="toTree">树形</el-button>
      </div>
    </template>
    <div ref="host" class="fs-ed-host"></div>
    <template #footer>
      <el-button @click="close">取消</el-button>
      <el-button type="primary" :loading="busy" @click="save">保存</el-button>
    </template>
  </el-dialog>
</template>

<script setup>
import { nextTick, onBeforeUnmount, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'

const props = defineProps({
  state: { type: Object, required: true },
})

const host = ref(null)
const busy = ref(false)
let inst = null
let loadSeq = 0
let openSeq = 0
const libPromises = new Map()

// CodeMirror 是独立 bundle（管理台用 Vite 资源 URL，本地页走 agent 内置静态资源），
// 这里按 URL 缓存一次加载，多个 Manager 共用同一个 window.hvCreateEditor。
function ensureLib(url) {
  if (window.hvCreateEditor) return Promise.resolve(window.hvCreateEditor)
  const src = url || '/assets/cm-editor.js'
  if (libPromises.has(src)) return libPromises.get(src)
  const p = new Promise((resolve, reject) => {
    // ui-allow: CodeMirror 按需加载独立 script（本地页走内置资源），Element 无对应能力
    const s = document.createElement('script')
    s.src = src
    s.async = true
    s.onload = () => {
      if (window.hvCreateEditor) resolve(window.hvCreateEditor)
      else reject(new Error('编辑器组件不可用'))
    }
    s.onerror = () => reject(new Error('编辑器组件加载失败'))
    document.head.appendChild(s)
  })
  libPromises.set(src, p)
  p.catch(() => libPromises.delete(src))
  return p
}

function destroyInst() {
  if (inst) {
    try { inst.destroy() } catch (e) { /* ignore */ }
    inst = null
  }
}

function mountEditor() {
  const st = props.state
  destroyInst()
  const my = ++loadSeq
  ensureLib(st.editorUrl).then((factory) => {
    if (my !== loadSeq || !st.open || !host.value) return
    inst = factory(host.value, {
      value: st.text,
      language: st.language || 'text',
      onSave: () => { save() },
      onEscape: () => { close() },
    })
  }).catch((e) => {
    if (my !== loadSeq) return
    ElMessage.error((e && e.message) || '编辑器组件加载失败')
    close()
  })
}

watch(() => [props.state.open, props.state.seq], ([open]) => {
  if (open) {
    openSeq = props.state.seq
    nextTick(() => mountEditor())
  }
  else {
    loadSeq++
    destroyInst()
  }
})

function onVisible(v) {
  if (!v) close()
}

function close() {
  props.state.open = false
}

function onClosed() {
  // 关闭动画期间又打开了新文件：这次 closed 事件属于上一轮，不能拆掉新实例
  if (props.state.open) return
  loadSeq++
  destroyInst()
  busy.value = false
  // 只有仍是同一次打开才回调 onClose，避免关旧文件时把新打开的状态清掉
  if (props.state.seq === openSeq && typeof props.state.onClose === 'function') {
    props.state.onClose()
  }
}

async function save() {
  if (busy.value || !inst) return
  const text = inst.getValue()
  busy.value = true
  try {
    if (typeof props.state.onSave === 'function') await props.state.onSave(text)
    close()
  }
  catch (e) {
    ElMessage.error((e && e.message) || '保存失败')
  }
  finally {
    busy.value = false
  }
}

function toTree() {
  const text = inst ? inst.getValue() : props.state.text
  if (typeof props.state.onTree === 'function') props.state.onTree(text)
  else close()
}

onBeforeUnmount(() => {
  loadSeq++
  destroyInst()
})
</script>

<style scoped>
.fs-ed-head {
  display: flex;
  align-items: center;
  gap: 10px;
  min-width: 0;
  padding-right: 28px;
}
.fs-ed-title {
  font-size: 13.5px;
  font-weight: 650;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.fs-ed-tree {
  flex: none;
}
.fs-ed-host {
  height: min(62vh, 560px);
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 6px;
  overflow: hidden;
}
.fs-ed-host :deep(.cm-editor) {
  height: 100%;
}
</style>

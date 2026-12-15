<template>
  <el-dialog
    :model-value="state.open"
    class="fv-dialog"
    width="min(960px, 96vw)"
    align-center
    append-to-body
    @update:model-value="onVisible"
    @closed="onClosed"
  >
    <template #header>
      <div class="fv-head">
        <span class="fv-name">{{ state.name }}</span>
        <span class="fv-size">{{ bytes(state.size) }}</span>
      </div>
    </template>

    <div class="fv-wrap">
      <!-- Hex：分页 4 KiB，按页跳转 -->
      <template v-if="state.mode === 'hex'">
        <div class="fv-bar">
          <span class="fv-lbl">偏移</span>
          <el-input
            v-model="hexInput"
            class="fv-off"
            size="small"
            title="输入偏移（0x 十六进制或十进制）"
            @keydown.enter="jump"
          />
          <el-button size="small" @click="jump">跳转</el-button>
          <el-button size="small" :disabled="hexOffset <= 0" @click="hexPrev">上一页</el-button>
          <el-button size="small" :disabled="hexOffset + HEX_PAGE >= state.size" @click="hexNext">下一页</el-button>
          <span class="fv-sp" />
          <span class="fv-muted">{{ hexInfo }}</span>
        </div>
        <div v-if="bodyMsg" :class="['fv-msg', bodyErr ? 'is-err' : '']">{{ bodyMsg }}</div>
        <pre v-else class="fv-pre fv-hex">{{ hexText }}</pre>
      </template>

      <!-- 尾部：最后 64 KiB 里取最后 N 行 -->
      <template v-else-if="state.mode === 'tail'">
        <div class="fv-bar">
          <el-select v-model="tailLines" size="small" class="fv-lines" @change="loadTail(false)">
            <el-option v-for="n in TAIL_LINES" :key="n" :label="n + ' 行'" :value="n" />
          </el-select>
          <el-switch
            v-if="hasStat"
            v-model="tailFollow"
            size="small"
            active-text="跟随 (2s)"
            @change="onFollowChange"
          />
          <el-button size="small" @click="loadTail(false)">刷新</el-button>
          <span class="fv-sp" />
          <span class="fv-muted">{{ tailInfo }}</span>
        </div>
        <div v-if="bodyMsg" :class="['fv-msg', bodyErr ? 'is-err' : '']">{{ bodyMsg }}</div>
        <pre v-else ref="tailPre" class="fv-pre fv-tail">{{ tailText }}</pre>
      </template>

      <!-- 只读文本：最多读 1 MiB，超出部分提示用 TAIL / HEX -->
      <template v-else>
        <div class="fv-bar">
          <el-switch v-model="textWrap" size="small" active-text="自动换行" />
          <el-button size="small" @click="loadText">刷新</el-button>
          <span class="fv-sp" />
          <span class="fv-muted">{{ textInfo }}</span>
        </div>
        <div v-if="bodyMsg" :class="['fv-msg', bodyErr ? 'is-err' : '']">{{ bodyMsg }}</div>
        <pre v-else :class="['fv-pre', 'fv-txt', { 'is-wrap': textWrap }]">{{ textText }}</pre>
      </template>
    </div>
  </el-dialog>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, ref, watch } from 'vue'
import { bytes, hexDump } from '@/shared/utils.js'

const props = defineProps({
  // 单例状态由 shared/file-viewer.js 维护：open/mode/name/size/opts/seq
  state: { type: Object, required: true },
})

const HEX_PAGE = 4096
const TAIL_SPAN = 64 * 1024
const TEXT_MAX = 1024 * 1024
const TAIL_LINES = [100, 200, 500, 1000]

const bodyMsg = ref('')
const bodyErr = ref(false)

// ---- hex
const hexOffset = ref(0)
const hexInput = ref('0x00000000')
const hexText = ref('')
const hexInfo = computed(() => {
  const size = props.state.size
  const page = Math.max(1, Math.ceil(size / HEX_PAGE))
  return '第 ' + (Math.floor(hexOffset.value / HEX_PAGE) + 1) + ' / ' + page + ' 页 · 每页 ' + bytes(HEX_PAGE)
})
let hexBusy = false

// ---- tail
const tailLines = ref(200)
const tailFollow = ref(false)
const tailText = ref('')
const tailInfo = ref('')
const tailPre = ref(null)
let tailLoading = false
let tailLastSize = -1
let followTimer = null
const hasStat = computed(() => !!(props.state.opts && props.state.opts.stat))

// ---- text
const textWrap = ref(true)
const textText = ref('')
const textInfo = ref('')

function clearBody() {
  bodyMsg.value = ''
  bodyErr.value = false
}

function failLoad(e) {
  bodyMsg.value = '读取失败：' + ((e && e.message) || e)
  bodyErr.value = true
}

// 每次 open 自增 seq：异步回调里比对，避免旧文件的读取结果写进新窗口
function alive(seq) {
  return seq === props.state.seq && props.state.open
}

function fmtOffset(n) {
  return '0x' + n.toString(16).padStart(8, '0').toUpperCase()
}

function loadHex() {
  const opts = props.state.opts
  if (!opts) return
  const seq = props.state.seq
  clearBody()
  const size = props.state.size
  if (size === 0) {
    hexText.value = ''
    bodyMsg.value = '空文件'
    return
  }
  hexBusy = true
  hexText.value = '读取中…'
  const len = Math.min(HEX_PAGE, size - hexOffset.value)
  Promise.resolve(opts.read(hexOffset.value, len)).then((res) => {
    if (!alive(seq)) return
    const arr = res instanceof Uint8Array ? res : new Uint8Array(res)
    hexText.value = hexDump(arr, hexOffset.value)
  }).catch((e) => {
    if (alive(seq)) failLoad(e)
  }).finally(() => {
    if (alive(seq)) hexBusy = false
  })
}

function setHexOffset(off) {
  hexOffset.value = off
  hexInput.value = fmtOffset(off)
}

function jump() {
  const size = props.state.size
  if (size <= 0) return
  const s = String(hexInput.value || '').trim()
  let n
  if (/^0x/i.test(s)) n = parseInt(s.slice(2), 16)
  else n = parseInt(s, 10)
  if (!isFinite(n) || n < 0) n = 0
  if (n > size - 1) n = Math.max(0, size - 1)
  setHexOffset(Math.floor(n / HEX_PAGE) * HEX_PAGE)
  loadHex()
}

function hexPrev() {
  if (hexOffset.value <= 0) return
  setHexOffset(Math.max(0, hexOffset.value - HEX_PAGE))
  loadHex()
}

function hexNext() {
  if (hexOffset.value + HEX_PAGE >= props.state.size) return
  setHexOffset(hexOffset.value + HEX_PAGE)
  loadHex()
}

function scrollTailBottom() {
  if (tailPre.value) tailPre.value.scrollTop = tailPre.value.scrollHeight
}

function loadTail(quiet) {
  const opts = props.state.opts
  if (!opts || tailLoading) return Promise.resolve()
  const seq = props.state.seq
  tailLoading = true
  if (!quiet) clearBody()
  const currentSize = () => Promise.resolve(opts.stat ? opts.stat() : props.state.size).then((n) => {
    const total = Number(n) || 0
    if (alive(seq)) props.state.size = total
    return total
  })
  return currentSize().then((total) => {
    if (!alive(seq)) return null
    const start = Math.max(0, total - TAIL_SPAN)
    const len = total - start
    if (len <= 0) {
      tailText.value = ''
      tailInfo.value = '空文件'
      return null
    }
    return Promise.resolve(opts.read(start, len)).then((res) => {
      if (!alive(seq)) return
      const arr = res instanceof Uint8Array ? res : new Uint8Array(res)
      const text = new TextDecoder('utf-8', { fatal: false }).decode(arr)
      const all = text.split('\n')
      if (all.length && all[all.length - 1] === '') all.pop()
      const shown = all.slice(Math.max(0, all.length - tailLines.value))
      const clipped = start > 0 ? '（仅显示最后 ' + bytes(len) + '）' : ''
      tailText.value = shown.join('\n')
      tailInfo.value = '最后 ' + shown.length + ' 行 · ' + bytes(len) + clipped +
        (quiet ? '' : ' · ' + new Date().toLocaleTimeString())
      nextTick(scrollTailBottom)
    })
  }).catch((e) => {
    if (alive(seq)) failLoad(e)
  }).finally(() => {
    if (alive(seq)) tailLoading = false
  })
}

function stopFollow() {
  if (followTimer) {
    clearInterval(followTimer)
    followTimer = null
  }
}

function onFollowChange(on) {
  stopFollow()
  if (!on || !hasStat.value) return
  loadTail(true)
  followTimer = setInterval(() => {
    const opts = props.state.opts
    if (!props.state.open || !opts || !opts.stat) return
    Promise.resolve(opts.stat()).then((n) => {
      if (!alive(props.state.seq) || !tailFollow.value) return
      const total = Number(n) || 0
      if (total !== tailLastSize) {
        tailLastSize = total
        loadTail(true)
      }
    }).catch(() => {})
  }, 2000)
}

function loadText() {
  const opts = props.state.opts
  if (!opts) return
  const seq = props.state.seq
  clearBody()
  const size = props.state.size
  const len = Math.min(size, TEXT_MAX)
  textInfo.value = '读取中…'
  Promise.resolve(opts.read(0, len)).then((res) => {
    if (!alive(seq)) return
    const arr = res instanceof Uint8Array ? res : new Uint8Array(res)
    textText.value = new TextDecoder('utf-8', { fatal: false }).decode(arr)
    textInfo.value = bytes(len) + (size > len ? '（仅前 1 MiB，更多用 TAIL / HEX）' : '')
  }).catch((e) => {
    if (alive(seq)) failLoad(e)
  })
}

function resetForOpen() {
  stopFollow()
  tailFollow.value = false
  tailLastSize = -1
  clearBody()
  hexText.value = ''
  tailText.value = ''
  textText.value = ''
  textInfo.value = ''
  tailInfo.value = ''
  const state = props.state
  const opts = state.opts || {}
  if (state.mode === 'hex') {
    setHexOffset(0)
    loadHex()
  } else if (state.mode === 'tail') {
    tailLines.value = Number(opts.lines) || 200
    loadTail(false)
  } else {
    textWrap.value = true
    loadText()
  }
}

watch(() => props.state.seq, () => {
  if (props.state.open) resetForOpen()
})

function onVisible(v) {
  props.state.open = v
}

function onClosed() {
  stopFollow()
  props.state.opts = null
  props.state.open = false
}

onBeforeUnmount(stopFollow)
</script>

<style scoped>
.fv-head {
  display: flex;
  align-items: center;
  gap: 10px;
  min-width: 0;
}
.fv-name {
  font-size: 13.5px;
  font-weight: 650;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.fv-size {
  margin-left: auto;
  color: var(--el-text-color-secondary);
  font-size: 12px;
  font-variant-numeric: tabular-nums;
}
.fv-wrap {
  display: flex;
  flex-direction: column;
  min-height: 0;
}
.fv-bar {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  font-size: 12px;
  padding-bottom: 8px;
  border-bottom: 1px solid var(--el-border-color-lighter);
}
.fv-lbl,
.fv-muted {
  color: var(--el-text-color-secondary);
}
.fv-off {
  width: 130px;
}
.fv-off :deep(.el-input__inner) {
  font-family: var(--mono, ui-monospace, Menlo, Consolas, monospace);
  font-size: 12px;
}
.fv-lines {
  width: 100px;
}
.fv-sp {
  flex: 1;
}
.fv-pre {
  margin: 0;
  padding: 10px 0 4px;
  overflow: auto;
  max-height: 64vh;
  font-family: var(--mono, ui-monospace, Menlo, Consolas, monospace);
  font-size: 12px;
  line-height: 1.55;
}
.fv-txt.is-wrap {
  white-space: pre-wrap;
  word-break: break-word;
}
.fv-msg {
  color: var(--el-text-color-secondary);
  font-size: 12.5px;
  padding: 8px 0;
}
.fv-msg.is-err {
  color: var(--el-color-danger);
  white-space: pre-wrap;
}
@media (max-width: 600px) {
  .fv-off {
    width: 104px;
  }
  .fv-pre {
    max-height: 60vh;
  }
}
</style>

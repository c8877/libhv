<template>
  <div :class="embedded ? 'tab-body' : 'panel'">
    <div v-if="!embedded" class="panel-head">
      <h2>文件管理</h2>
      <el-tag v-if="sys && fsOn" :type="writable ? 'success' : 'info'" size="small">{{ writable ? '读写' : '只读' }}</el-tag>
      <span class="spacer" />
      <el-button type="primary" size="small" :disabled="!sys || !fsOn" @click="toggle">{{ expanded ? '收起文件管理' : '打开文件管理' }}</el-button>
    </div>
    <div v-if="tabState" class="tab-empty">{{ tabState }}</div>
    <div v-show="!tabState" ref="fsHost" class="fs-host"></div>
    <div v-if="!embedded" class="fs-card">
      <div class="mono fs-line">
        <template v-if="!sys">{{ sysEmpty || '正在读取设备能力…' }}</template>
        <template v-else-if="fsOn">{{ root }} · 单文件上限 {{ maxMb }} MB<span v-if="usage"> · {{ usage }}</span><span v-if="!writable"> · 当前角色只能浏览和下载</span></template>
        <template v-else>该设备未启用文件服务（可在「能力配置」中开启）</template>
      </div>
    </div>
  </div>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { bytes } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { withRequestId } from '@/shared/api.js'
import editorUrl from '../../../../../shared/web/cm-editor.bundle.js?url'
import '../../../../../shared/web/table-ui.js'
import '../../../../../shared/web/fs-ui.js'
import '@/shared/file-viewer.js'
import '@/shared/fs-ui-bridge.js'

const RtunnelFs = window.RtunnelFs
const { isPhone } = useBreakpoint()

const props = defineProps({
  devid: { type: String, default: '' },
  sys: { type: Object, default: null },
  canEdit: { type: Boolean, default: false },
  embedded: { type: Boolean, default: false },   // 嵌在 tab 里时不画 .panel 与外层标题
  // 本地页经 relay 路径前缀访问，WS 地址由外层传入；管理台留空用默认地址
  wsUrl: { type: String, default: '' },
  // 本地页的编辑器脚本由 agent 内置资源提供
  editorUrl: { type: String, default: '' },
  // 当前目录：由 URL 的 ?path= 决定，前进/后退能回到之前的目录
  path: { type: String, default: '' },
  // 根目录覆盖：插件 schema 的 fs 卡片可指定用 "/" 浏览整个文件系统（不受设备 fs_root 限制）
  rootOverride: { type: String, default: '' },
  // sys 为空时的提示：没有设备权限/设备不存在时由外层传入，避免一直显示「正在读取」
  sysEmpty: { type: String, default: '' }
})
const emit = defineEmits(['path'])
function withRootParam(u) {
  if (!props.rootOverride) return u
  return u + (u.includes('?') ? '&' : '?') + 'root=' + encodeURIComponent(props.rootOverride)
}

const caps = computed(() => (props.sys && props.sys.caps) || {})
const fsOn = computed(() => !!caps.value.fs)
const writable = computed(() => !!caps.value.fs_rw && props.canEdit)
const root = computed(() => props.rootOverride || caps.value.fs_root || '/opt/data/files')
const maxMb = computed(() => caps.value.fs_max_mb || 512)

const space = ref(null)
const usage = computed(() => {
  const s = space.value
  if (!s || !s.total_kb) return ''
  const used = Math.max(0, s.total_kb - s.free_kb)
  return '已用 ' + bytes(used * 1024) + ' / ' + bytes(s.total_kb * 1024)
})

// 嵌在 tab 里时不再画说明条：能力未就绪/未开启展示空状态，正常时信息进管理器工具栏
const tabState = computed(() => {
  if (!props.embedded) return ''
  if (!props.sys) return props.sysEmpty || '正在读取设备能力…'
  if (!fsOn.value) return '该设备未启用文件服务（可在「能力配置」中开启）'
  return ''
})

const noteText = computed(() => {
  if (!fsOn.value) return ''
  // 手机宽度放不下三段：省略「上限」，只留根目录和已用空间
  let s = root.value
  if (!isPhone.value) s += ' · 上限 ' + maxMb.value + ' MB'
  if (usage.value) s += ' · ' + usage.value
  else if (isPhone.value) s += ' · 上限 ' + maxMb.value + ' MB'
  if (!writable.value) s += ' · 只读'
  return s
})

let fm = null
const expanded = ref(false)
const fsHost = ref(null)

function ensureManager() {
  // watch(fsOn, immediate) 可能在容器挂载前触发，此时先不建实例；
  // onMounted / 后续 autoOpen 会再调一次，避免创建一个没有宿主的 shadow 根。
  if (!fsHost.value) return null
  if (fm) {
    if (fm.host && fm.host.parentNode !== fsHost.value) fsHost.value.appendChild(fm.host)
    return fm
  }
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://'
  fm = RtunnelFs.createManager({
    inline: true,
    container: fsHost.value,
    wsUrl: withRootParam(props.wsUrl || withRequestId(proto + location.host + '/ws/fs/' + encodeURIComponent(props.devid))),
    title: '文件管理 - ' + props.devid,
    editorUrl: props.editorUrl || editorUrl,
    initialPath: props.path || '/',
    note: noteText.value,
    noteWarn: !writable.value,
    onClose: () => { expanded.value = false },
    onSpace: (s) => { space.value = s },
    // 目录变了就写回 URL；默认根目录不写，避免链接里挂一个无意义的 path=/
    onList: (r) => {
      const p = (r && r.path) || '/'
      const v = p === '/' ? '' : p
      if (v !== (props.path || '')) emit('path', v)
    },
  })
  return fm
}

// 根目录、上限、已用空间或只读状态变化时同步工具栏说明
watch(noteText, (t) => { if (fm) fm.setNote(t, !writable.value) })

// 前进/后退改 ?path= 时跟着进目录；未连接时先记下目标，连上后由 open() 拉取
watch(() => props.path, (v) => {
  if (!fm) return
  const want = v || '/'
  if (want === fm.cwd) return
  if (fm.connected) fm.load(want)
  else fm.cwd = want
})

function toggle() {
  if (!props.devid || !fsOn.value) return
  const m = ensureManager()
  if (!m) return
  if (expanded.value) {
    m.close()
    expanded.value = false
    return
  }
  expanded.value = true
  m.open()
  nextTick(() => { if (fsHost.value) fsHost.value.scrollIntoView({ block: 'nearest' }) })
}

// 嵌在 tab 里时，切换到该 tab 就等于打开文件管理
function autoOpen() {
  if (!props.embedded || !props.devid || !fsOn.value) return
  const m = ensureManager()
  if (!m) return
  if (!expanded.value) {
    expanded.value = true
    m.open()
  }
}

// 能力配置里有文件管理时只更新状态，不自动展开；列表在首次展开时才连接加载
watch(fsOn, (on) => {
  if (on) {
    nextTick(autoOpen)
    return
  }
  space.value = null
  if (fm) {
    fm.close()
    expanded.value = false
  }
}, { immediate: true })

// 同一个路由组件会在设备之间复用，换设备时重建会话，避免连到上一个设备
watch(() => props.devid, () => {
  space.value = null
  expanded.value = false
  if (fm) {
    fm.destroy()
    fm = null
  }
  nextTick(autoOpen)
})

onMounted(() => { nextTick(autoOpen) })

onBeforeUnmount(() => {
  if (fm) {
    fm.destroy()
    fm = null
  }
})
</script>

<style scoped>
.tab-body { min-width: 0; }
.tab-empty {
  padding: 48px 16px;
  text-align: center;
  color: var(--el-text-color-secondary);
  font-size: 13px;
}
.fs-card {
  padding: 4px 0 2px;
}
.fs-line {
  color: var(--muted);
  font-size: 12px;
  overflow-wrap: anywhere;
}
.fs-host {
  margin-top: 10px;
}
.tab-body .fs-host { margin-top: 0; }
</style>

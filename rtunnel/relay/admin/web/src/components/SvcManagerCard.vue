<template>
  <div :class="embedded ? 'tab-body' : 'panel'">
    <div v-if="!embedded" class="panel-head">
      <h2>服务管理</h2>
      <el-tag v-if="sys && svcOn" :type="writable ? 'success' : 'info'" size="small">{{ writable ? '可控制' : '只读' }}</el-tag>
      <span class="spacer" />
      <el-button type="primary" size="small" :disabled="!sys || !svcOn" @click="toggle">{{ expanded ? '收起服务管理' : '打开服务管理' }}</el-button>
    </div>
    <div v-if="tabState" class="tab-empty">{{ tabState }}</div>
    <div v-show="!tabState" ref="svcHost" class="svc-host"></div>
    <div v-if="!embedded" class="svc-card">
      <div class="mono svc-line">
        <template v-if="!sys">{{ sysEmpty || '正在读取设备能力…' }}</template>
        <template v-else-if="svcOn">systemd 服务管理<span v-if="!writable"> · 当前角色只能查看和读日志</span></template>
        <template v-else>该设备未启用 systemd 服务管理</template>
      </div>
    </div>
  </div>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { withRequestId } from '@/shared/api.js'
import '../../../../../shared/web/table-ui.js'
import '../../../../../shared/web/svc-ui.js'

const RtunnelSvc = window.RtunnelSvc

const props = defineProps({
  devid: { type: String, default: '' },
  sys: { type: Object, default: null },
  canEdit: { type: Boolean, default: false },
  embedded: { type: Boolean, default: false },   // 嵌在 tab 里时不画 .panel 与外层标题
  // 本地页经 relay 路径前缀访问，WS 地址由外层传入；管理台留空用默认地址
  wsUrl: { type: String, default: '' },
  // sys 为空时的提示：没有设备权限/设备不存在时由外层传入
  sysEmpty: { type: String, default: '' }
})

const caps = computed(() => (props.sys && props.sys.caps) || {})
const svcOn = computed(() => !!caps.value.svc)
const writable = computed(() => !!caps.value.svc_rw && props.canEdit)

// 嵌在 tab 里时不再画说明条：能力未就绪/未开启展示空状态
const tabState = computed(() => {
  if (!props.embedded) return ''
  if (!props.sys) return props.sysEmpty || '正在读取设备能力…'
  if (!svcOn.value) return '该设备未启用 systemd 服务管理'
  return ''
})

let sm = null
const expanded = ref(false)
const svcHost = ref(null)

function ensureManager() {
  // 容器还没挂载时不要建实例，否则 shadow 根永远挂不上去
  if (!svcHost.value) return null
  if (sm) {
    if (sm.host && sm.host.parentNode !== svcHost.value) svcHost.value.appendChild(sm.host)
    return sm
  }
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://'
  sm = RtunnelSvc.createManager({
    inline: true,
    container: svcHost.value,
    wsUrl: props.wsUrl || withRequestId(proto + location.host + '/ws/svc/' + encodeURIComponent(props.devid)),
    title: '服务管理 - ' + props.devid,
    onClose: () => { expanded.value = false }
  })
  return sm
}

function toggle() {
  if (!props.devid || !svcOn.value) return
  const m = ensureManager()
  if (!m) return
  if (expanded.value) {
    m.close()
    expanded.value = false
    return
  }
  expanded.value = true
  m.open()
  nextTick(() => { if (svcHost.value) svcHost.value.scrollIntoView({ block: 'nearest' }) })
}

// 嵌在 tab 里时，切换到该 tab 就等于打开服务管理
function autoOpen() {
  if (!props.embedded || !props.devid || !svcOn.value) return
  const m = ensureManager()
  if (!m) return
  if (!expanded.value) {
    expanded.value = true
    m.open()
  }
}

// 设备不支持时收起；同一路由组件在设备之间复用，换设备时重建会话
watch(svcOn, (on) => {
  if (on) {
    nextTick(autoOpen)
    return
  }
  if (sm) {
    sm.close()
    expanded.value = false
  }
}, { immediate: true })

watch(() => props.devid, () => {
  expanded.value = false
  if (sm) {
    sm.destroy()
    sm = null
  }
  nextTick(autoOpen)
})

onMounted(() => { nextTick(autoOpen) })

onBeforeUnmount(() => {
  if (sm) {
    sm.destroy()
    sm = null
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
.svc-card {
  padding: 4px 0 2px;
}
.svc-line {
  color: var(--muted);
  font-size: 12px;
  overflow-wrap: anywhere;
}
.svc-host {
  margin-top: 10px;
}
.tab-body .svc-host { margin-top: 0; }
</style>

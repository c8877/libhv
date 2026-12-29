<template>
  <div class="relay-runtime">
    <div class="relay-runtime-bar">
      <el-tag size="small" effect="plain" disable-transitions :type="status.type">{{ status.label }}</el-tag>
      <span>活动版本 <strong class="mono">{{ version || '—' }}</strong></span>
      <span v-if="item.arch" class="muted mono">{{ item.arch }}</span>
      <span v-if="item.previous_version" class="muted">上一版本 {{ item.previous_version }}</span>
      <span class="spacer" />
      <el-button v-if="item.has_doc" size="small" @click="docOpen = true">使用说明</el-button>
      <el-button size="small" :loading="schemaLoading" @click="refresh">刷新状态与界面</el-button>
    </div>

    <el-alert v-if="item.error" type="warning" :closable="false" show-icon
              title="插件运行异常" :description="item.error" />
    <el-alert v-if="!item.enabled" type="info" :closable="false" show-icon title="插件已停用，仅可查看界面" />
    <el-alert v-else-if="!item.loaded && !item.error" type="info" :closable="false" show-icon
              title="插件已启用，调用时会自动加载" />
    <el-alert v-if="schemaWarn" type="warning" :closable="false" show-icon :title="schemaWarn" />

    <AsyncState :loading="schemaLoading" :error="schemaError" error-title="无法读取插件界面"
                :empty="!cards.length" empty-text="该插件没有提供此处的功能界面" @retry="loadSchema">
      <el-select v-if="navOptions.length > 1 && isPhone" v-model="group" aria-label="插件功能分组"
                 :options="navOptions" />
      <el-segmented v-else-if="navOptions.length > 1" v-model="group" :options="navOptions" />
      <PluginCards :key="group + ':' + item.enabled" :cards="cards" devid="relay" :plugin-id="item.id"
                   :write-ops="writeOps" :can-write="canWrite && item.enabled" :available="item.enabled"
                   :transport="transport" @loaded="emit('refresh')" />
    </AsyncState>

    <el-collapse v-if="canWrite" class="relay-runtime-manage">
      <el-collapse-item name="manage" title="插件管理">
        <div class="relay-runtime-actions">
          <el-button v-if="!item.enabled" size="small" type="primary" :loading="busy" @click="act('enable')">启用</el-button>
          <el-button v-else-if="!item.loaded" size="small" :disabled="busy" @click="act('load')">立即加载</el-button>
          <el-button v-if="item.enabled && item.loaded" size="small" :disabled="busy" @click="act('reload')">重载</el-button>
          <el-button v-if="item.enabled" size="small" :disabled="busy" @click="act('disable')">停用…</el-button>
          <el-button v-if="item.previous_version" size="small" :disabled="busy" @click="act('rollback')">回滚…</el-button>
          <el-button v-if="item.versions?.some((v) => !v.builtin)" size="small" type="danger" plain
                     :disabled="busy" @click="act('remove')">移除…</el-button>
        </div>
      </el-collapse-item>
    </el-collapse>

    <el-drawer v-model="docOpen" :title="'使用说明 · ' + (item.name || item.id)" :size="isPhone ? '100%' : '640px'"
               destroy-on-close @open="loadDoc">
      <AsyncState :loading="docLoading" :error="docError" :empty="!doc" error-title="无法读取使用说明"
                  empty-text="当前活动版本没有使用说明" @retry="loadDoc">
        <MarkdownView :source="doc" />
      </AsyncState>
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import AsyncState from '@/components/AsyncState.vue'
import MarkdownView from '@/components/MarkdownView.vue'
import PluginCards from '@/components/plugin/PluginCards.vue'
import { Api } from '@/shared/api.js'
import { relayPluginStatus } from '@/shared/plugin-actions.js'
import { schemaNote } from '@/shared/plugin-schema.js'
import { can } from '@/shared/store.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'

const props = defineProps({ item: { type: Object, required: true } })
const emit = defineEmits(['refresh'])
const { isPhone } = useBreakpoint()
const version = computed(() => props.item.active_version || props.item.version)
const status = computed(() => relayPluginStatus(props.item))
const canWrite = computed(() => can('plugin.write'))
const apiPath = computed(() => '/api/v1/relay-plugins/' + encodeURIComponent(props.item.id))
const busy = ref(false)
const schema = ref(null)
const schemaError = ref('')
const schemaLoading = ref(false)
const group = ref('')
const docOpen = ref(false)
const doc = ref('')
const docError = ref('')
const docLoading = ref(false)
const ui = computed(() => schema.value?.schema)
const nav = computed(() => {
  if (Array.isArray(ui.value?.nav) && ui.value.nav.length) return ui.value.nav
  return Array.isArray(ui.value?.cards) ? [{ id: 'main', cards: ui.value.cards }] : []
})
const navOptions = computed(() => nav.value.map((g) => ({ label: g.label || g.id, value: g.id })))
const cards = computed(() => (nav.value.find((g) => g.id === group.value) || nav.value[0])?.cards || [])
const schemaWarn = computed(() => schemaNote(schema.value?.schema_version))
const writeOps = computed(() => (props.item.ops || []).filter((op) => op.write).map((op) => op.name))
const transport = {
  writePerm: 'plugin.write',
  call(pid, op, params) {
    return Api.post('/api/v1/relay-plugins/' + encodeURIComponent(pid) + '/call', { op, params })
  },
}

let schemaSeq = 0
async function loadSchema() {
  const seq = ++schemaSeq
  schema.value = null
  schemaError.value = ''
  schemaLoading.value = props.item.has_ui
  if (!props.item.has_ui) return
  try {
    const r = await Api.get(apiPath.value + '/schema')
    if (seq !== schemaSeq) return
    if (!r?.schema) throw new Error('宿主未返回界面定义')
    schema.value = r
    if (!nav.value.some((g) => g.id === group.value)) group.value = nav.value[0]?.id || ''
  } catch (e) {
    if (seq === schemaSeq) schemaError.value = e.message
  } finally {
    if (seq === schemaSeq) schemaLoading.value = false
  }
}
watch([apiPath, version, () => props.item.has_ui], loadSchema, { immediate: true })

let docSeq = 0
async function loadDoc() {
  const seq = ++docSeq
  docLoading.value = true
  docError.value = ''
  doc.value = ''
  try {
    const r = await Api.get(apiPath.value + '/doc')
    if (seq === docSeq) doc.value = r.doc || ''
  } catch (e) {
    if (seq === docSeq) docError.value = e.message
  } finally {
    if (seq === docSeq) docLoading.value = false
  }
}
watch([apiPath, version], () => { if (docOpen.value) loadDoc() })

function refresh() {
  emit('refresh')
  loadSchema()
}

async function act(action) {
  if (!canWrite.value || busy.value) return
  const id = props.item.id
  const path = apiPath.value
  const previous = props.item.previous_version
  const confirm = {
    disable: ['停用插件', '停用 ' + id + ' 后将不能调用它的功能，直到重新启用。'],
    rollback: ['回滚插件', '把 ' + id + ' 的活动版本切换到 ' + previous + '？'],
    remove: ['移除插件', '从当前 Relay 移除 ' + id + ' 的全部非随包版本？'],
  }[action]
  if (confirm) {
    try {
      await ElMessageBox.confirm(confirm[1], confirm[0], { type: 'warning' })
    } catch {
      return
    }
  }
  busy.value = true
  try {
    const r = await Api.post(path + '/action', action === 'rollback' ? { action, version: previous } : { action })
    if (r?.ok !== true) throw new Error(r?.error || '宿主未确认操作成功')
    ElMessage.success({ enable: '已启用', disable: '已停用', load: '已加载', reload: '已重载',
      rollback: '已回滚', remove: '已移除现场版本' }[action])
    if (action === 'reload') loadSchema()
  } catch (e) {
    ElMessage.error('操作失败：' + e.message)
  } finally {
    emit('refresh')
    busy.value = false
  }
}
</script>

<style scoped>
.relay-runtime { display: grid; gap: 12px; min-width: 0; }
.relay-runtime-bar, .relay-runtime-actions { display: flex; align-items: center; flex-wrap: wrap; gap: 8px; }
.relay-runtime-bar { padding: 10px 12px; border-radius: 8px; background: var(--el-fill-color-light); font-size: 13px; }
.relay-runtime :deep(.el-button + .el-button) { margin-left: 0; }
.relay-runtime-manage { margin-top: 4px; }
</style>

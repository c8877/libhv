<template>
  <div class="plg-view">
    <div class="plg-head">
      <span class="plg-title">插件</span>
      <el-select v-model="current" size="small" class="plg-pick" placeholder="选择插件">
        <el-option v-for="p in plugins" :key="p.id" :value="p.id"
                   :label="p.name + (p.version ? ' · ' + p.version : '')" />
      </el-select>
      <el-tag v-if="selected" size="small" effect="plain" :type="selected.loaded ? 'success' : 'info'">
        {{ selected.loaded ? '已加载' : '未加载' }}
      </el-tag>
      <el-tag v-if="selected && selected.builtin" size="small" effect="plain">随包</el-tag>
      <span class="spacer" />
      <el-button size="small" :loading="loading" @click="loadList">刷新</el-button>
    </div>

    <el-alert v-if="err" type="error" :closable="false" show-icon :title="err" />
    <el-alert v-if="selected && selected.error" type="warning" :closable="false" show-icon
              :title="'插件状态：' + selected.error" />

    <!-- 插件管理：本地页没有账号体系，不允许安装/卸载 -->
    <section v-if="!isLocal" class="plg-card">
      <div class="plg-card-h">
        <span class="plg-card-t">插件管理</span>
        <span class="plg-sub">安装包需先上传到设备文件目录（文件页签），再填绝对路径</span>
      </div>
      <div class="plg-install">
        <el-input v-model="installPath" size="small" placeholder="/opt/data/files/libxxx.so" clearable />
        <el-button size="small" type="primary" :loading="installing" :disabled="!canWrite"
                   @click="install">安装</el-button>
        <span v-if="!canWrite" class="plg-hint">需要「管理插件」权限</span>
      </div>
      <el-table :data="plugins" size="small" class="plg-table">
        <el-table-column prop="id" label="ID" width="120" />
        <el-table-column prop="name" label="名称" min-width="140" show-overflow-tooltip />
        <el-table-column prop="version" label="版本" width="110" />
        <el-table-column label="状态" width="100">
          <template #default="{ row }">
            <el-tag size="small" effect="plain" :type="row.loaded ? 'success' : (row.enabled ? 'warning' : 'info')">
              {{ row.loaded ? '已加载' : (row.enabled ? '加载失败' : '未加载') }}
            </el-tag>
          </template>
        </el-table-column>
        <el-table-column label="来源" width="80">
          <template #default="{ row }">{{ row.builtin ? '随包' : '安装' }}</template>
        </el-table-column>
        <el-table-column label="操作" width="230" fixed="right">
          <template #default="{ row }">
            <el-button link size="small" type="primary" :disabled="!canWrite || row.loaded"
                       @click="action(row, 'plugin_load', '加载')">加载</el-button>
            <el-button link size="small" :disabled="!canWrite || !row.loaded"
                       @click="action(row, 'plugin_unload', '卸载')">卸载</el-button>
            <el-button link size="small" :disabled="!canWrite || !row.loaded"
                       @click="action(row, 'plugin_reload', '重载')">重载</el-button>
            <el-button link size="small" type="danger" :disabled="!canWrite || row.builtin"
                       @click="remove(row)">删除</el-button>
          </template>
        </el-table-column>
        <template #empty><el-empty description="还没有插件" :image-size="46" /></template>
      </el-table>
    </section>

    <template v-if="selected && selected.loaded">
      <el-tabs v-if="nav.length > 1" v-model="cat" class="plg-tabs">
        <el-tab-pane v-for="g in nav" :key="g.id" :label="g.label" :name="g.id" />
      </el-tabs>
      <PluginCards v-if="cards.length" :cards="cards" :devid="devid" :is-local="isLocal"
                   :plugin-id="current" :write-ops="writeOps" :can-write="canWrite" />
      <el-empty v-else :description="'「' + (groupLabel || '该分组') + '」暂未提供 schema 界面，完整功能在设备详情的系统运维页'"
                :image-size="54" />
    </template>
    <el-empty v-else-if="!selected" description="设备上没有安装插件" :image-size="54" />
  </div>
</template>

<script setup>
import { computed, onMounted, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import PluginCards from '@/components/plugin/PluginCards.vue'

const props = defineProps({
  devid: { type: String, required: true },
  isLocal: { type: Boolean, default: false },
  plugin: { type: String, default: '' },
})
const emit = defineEmits(['plugin'])

const plugins = ref([])
const current = ref(props.plugin)
const cat = ref('')
const schema = ref(null)
const loading = ref(false)
const err = ref('')
const installPath = ref('')
const installing = ref(false)
const canWrite = computed(() => props.isLocal || can('device.plugin.write'))

const selected = computed(() => plugins.value.find((p) => p.id === current.value) || null)
const nav = computed(() => (schema.value && Array.isArray(schema.value.nav)) ? schema.value.nav : [])
const writeOps = computed(() => ((selected.value && selected.value.ops) || [])
  .filter((o) => o.write).map((o) => o.name))
const groupLabel = computed(() => {
  const g = nav.value.find((x) => x.id === cat.value)
  return g ? g.label : ''
})
const cards = computed(() => {
  const g = nav.value.find((x) => x.id === cat.value) || nav.value[0]
  return (g && Array.isArray(g.cards)) ? g.cards : []
})

function call(op, params) {
  return Api.post('/api/v1/agents/' + encodeURIComponent(props.devid) + '/plugin', { op, params: params || {} })
}

async function loadList() {
  loading.value = true
  err.value = ''
  try {
    const r = await call('plugin_list')
    if (!r || r.ok !== true) {
      err.value = (r && r.error) || '读取插件列表失败'
      return
    }
    plugins.value = (r.data && r.data.items) || []
    const ids = plugins.value.map((p) => p.id)
    if (!ids.includes(current.value)) current.value = ids[0] || ''
    await loadSchema()
  } catch (e) {
    err.value = e.message || String(e)
  } finally {
    loading.value = false
  }
}

async function loadSchema() {
  schema.value = null
  cat.value = ''
  if (!current.value) return
  const p = plugins.value.find((x) => x.id === current.value)
  if (!p || !p.loaded || !p.has_ui) return
  const r = await call('plugin_schema', { id: current.value })
  if (!r || r.ok !== true) {
    err.value = (r && r.error) || '读取插件界面失败'
    return
  }
  schema.value = (r.data && r.data.schema) || {}
  const first = nav.value[0]
  cat.value = first ? first.id : ''
}

async function action(row, op, label) {
  try {
    const r = await call(op, { id: row.id })
    if (!r || r.ok !== true) {
      ElMessage.error((r && r.error) || (label + '失败'))
      return
    }
    ElMessage.success(label + '成功')
    await loadList()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

async function remove(row) {
  try {
    await ElMessageBox.confirm('删除插件 ' + row.id + '？文件会从设备上移除。', '删除插件', { type: 'warning' })
  } catch (e) {
    return
  }
  await action(row, 'plugin_delete', '删除')
}

async function install() {
  if (!installPath.value.trim()) return
  installing.value = true
  try {
    const r = await call('plugin_install', { path: installPath.value.trim() })
    if (!r || r.ok !== true) {
      ElMessage.error((r && r.error) || '安装失败')
      return
    }
    ElMessage.success('已安装')
    installPath.value = ''
    await loadList()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    installing.value = false
  }
}

watch(current, () => {
  emit('plugin', current.value)
  loadSchema()
})
watch(() => props.plugin, (v) => { if (v && v !== current.value) current.value = v })

onMounted(loadList)
defineExpose({ reload: loadList })
</script>

<style scoped>
.plg-view { display: flex; flex-direction: column; gap: 12px; }
.plg-head { display: flex; align-items: center; gap: 8px; }
.plg-title { font-weight: 600; }
.plg-pick { width: 230px; }
.spacer { flex: 1; }
.plg-card { border: 1px solid var(--el-border-color-light); border-radius: 8px; padding: 12px 14px; }
.plg-card-h { display: flex; align-items: baseline; gap: 8px; margin-bottom: 8px; }
.plg-card-t { font-weight: 600; }
.plg-sub { color: var(--el-text-color-secondary); font-size: 12px; }
.plg-install { display: flex; align-items: center; gap: 8px; margin-bottom: 10px; }
.plg-install .el-input { max-width: 420px; }
.plg-hint { color: var(--el-text-color-secondary); font-size: 12px; }
.plg-table { width: 100%; }
</style>

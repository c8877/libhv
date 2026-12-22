<template>
  <div class="page-stack">
    <div class="panel">
      <div class="panel-head">
        <div class="head-main">
          <h2>插件</h2>
          <span class="muted">本机客户端插件（--plugin-dir，默认 ~/.rtunnel/plugins）</span>
        </div>
        <span class="spacer" />
        <el-button :icon="Refresh" :loading="refreshing" @click="rescan">刷新</el-button>
        <el-button type="primary" :icon="Upload" @click="openInstall">安装插件</el-button>
      </div>

      <el-alert
        v-if="loadError"
        class="last-error"
        type="error"
        :closable="false"
        show-icon
        :title="'读取插件失败：' + loadError"
      />

      <el-table v-loading="loading && !plugins.length" :data="rows" size="small" class="w-full" row-key="id">
        <el-table-column label="插件" min-width="220">
          <template #default="{ row }">
            <div class="plug-name">
              <span class="mono">{{ row.id }}</span>
              <el-tag disable-transitions v-if="row.builtin" size="small" effect="plain">随包</el-tag>
            </div>
            <div class="muted small">{{ row.name || row.id }}</div>
            <div v-if="row.description" class="muted small one-line" :title="row.description">{{ row.description }}</div>
          </template>
        </el-table-column>
        <el-table-column label="状态" width="120">
          <template #default="{ row }">
            <el-tag disable-transitions size="small" effect="plain" :type="stateOf(row).type">
              {{ stateOf(row).label }}
            </el-tag>
          </template>
        </el-table-column>
        <el-table-column label="版本" width="150">
          <template #default="{ row }">
            <span class="mono">{{ row.active_version || row.version || '-' }}</span>
            <div v-if="row.version_count > 1" class="muted small">共 {{ row.version_count }} 个版本</div>
          </template>
        </el-table-column>
        <el-table-column label="最近使用" width="110">
          <template #default="{ row }">
            <span class="muted small">{{ row.loaded ? fmtIdle(row.idle_ms) + '前' : '—' }}</span>
          </template>
        </el-table-column>
        <el-table-column label="操作" width="250" align="right">
          <template #default="{ row }">
            <div class="plug-acts">
              <el-button link type="primary" @click="openPlugin(row)">界面</el-button>
              <el-button v-if="!row.enabled" link type="primary" :loading="busy[row.id]" @click="doAction(row, 'enable')">启用</el-button>
              <el-button v-else link :loading="busy[row.id]" @click="doAction(row, 'disable')">停用</el-button>
              <el-button v-if="row.enabled && !row.loaded" link :loading="busy[row.id]" @click="doAction(row, 'load')">加载</el-button>
              <el-button link :loading="busy[row.id]" @click="doAction(row, 'reload')">重载</el-button>
              <el-button link type="danger" :loading="busy[row.id]" @click="removePlugin(row)">移除</el-button>
            </div>
          </template>
        </el-table-column>
        <template #empty>
          <div class="empty-box">本机还没有安装插件</div>
        </template>
      </el-table>

      <div v-if="total > per" class="list-pager">
        <el-pagination v-model:current-page="page" :page-size="per" :total="total"
                       layout="prev, pager, next, total" background />
      </div>
    </div>

    <el-drawer
      v-model="drawer"
      :title="selected ? (selected.name || selected.id) : '插件'"
      :size="isPhone ? '100%' : '860px'"
      @closed="onDrawerClosed"
    >
      <template v-if="selected">
        <div class="plug-detail-head">
          <span class="mono">{{ selected.id }}</span>
          <el-tag disable-transitions size="small" effect="plain" :type="stateOf(selected).type">
            {{ stateOf(selected).label }}
          </el-tag>
          <el-tag v-if="selected.kind" disable-transitions size="small" effect="plain">{{ selected.kind }}</el-tag>
          <span class="spacer" />
          <el-button v-if="selected.has_doc" size="small" @click="openDoc">说明</el-button>
          <el-button v-if="!selected.enabled" size="small" type="primary" :loading="busy[selected.id]"
                     @click="doAction(selected, 'enable')">启用</el-button>
          <el-button v-else size="small" :loading="busy[selected.id]" @click="doAction(selected, 'disable')">停用</el-button>
          <el-button size="small" :loading="busy[selected.id]" @click="doAction(selected, 'reload')">重载</el-button>
        </div>

        <el-descriptions :column="2" border size="small" class="plug-desc">
          <el-descriptions-item label="ID"><span class="mono">{{ selected.id }}</span></el-descriptions-item>
          <el-descriptions-item label="名称">{{ selected.name || '-' }}</el-descriptions-item>
          <el-descriptions-item label="当前版本"><span class="mono">{{ selected.active_version || selected.version || '-' }}</span></el-descriptions-item>
          <el-descriptions-item label="上一版本"><span class="mono">{{ selected.previous_version || '-' }}</span></el-descriptions-item>
          <el-descriptions-item label="架构"><span class="mono">{{ selected.arch || '-' }}</span></el-descriptions-item>
          <el-descriptions-item label="最近使用">{{ selected.loaded ? fmtIdle(selected.idle_ms) + '前' : '—' }}</el-descriptions-item>
          <el-descriptions-item label="启用"><el-tag size="small" :type="selected.enabled ? 'success' : 'info'" effect="plain">{{ selected.enabled ? '是' : '否' }}</el-tag></el-descriptions-item>
          <el-descriptions-item label="已加载"><el-tag size="small" :type="selected.loaded ? 'success' : 'info'" effect="plain">{{ selected.loaded ? '是' : '否' }}</el-tag></el-descriptions-item>
          <el-descriptions-item label="操作" :span="2">
            <div v-if="(selected.ops || []).length" class="plug-ops">
              <el-tag v-for="o in selected.ops" :key="o.name" size="small" effect="plain" :type="o.write ? 'warning' : 'info'">
                {{ o.name }}{{ o.write ? '（写）' : '' }}
              </el-tag>
            </div>
            <span v-else class="muted small">无</span>
          </el-descriptions-item>
        </el-descriptions>

        <el-alert v-if="selected.error" class="plug-alert" type="warning" :closable="false" show-icon
                  :title="'插件状态：' + selected.error" />

        <div class="plug-section">
          <div class="plug-section-head">
            <span class="plug-section-title">版本</span>
            <el-button v-if="selected.previous_version" link size="small" type="primary"
                       :loading="busy[selected.id]"
                       @click="doAction(selected, 'rollback')">回滚到 {{ selected.previous_version }}</el-button>
          </div>
          <div v-for="v in selected.versions || []" :key="v.version" class="plug-ver-row">
            <span class="mono">{{ v.version }}</span>
            <el-tag v-if="v.active" size="small" type="success" effect="plain">当前</el-tag>
            <el-tag v-if="v.builtin" size="small" effect="plain">随包</el-tag>
            <span class="muted small">{{ v.installed_at ? timeShort(v.installed_at) + ' 安装' : '' }}</span>
            <span class="spacer" />
            <el-button v-if="!v.active" link size="small" type="primary" :loading="busy[selected.id]"
                       @click="doAction(selected, 'activate', v.version)">切换到此版本</el-button>
            <el-button v-if="!v.active && !v.builtin" link size="small" type="danger"
                       :loading="busy[selected.id]"
                       @click="doAction(selected, 'delete_version', v.version)">删除版本</el-button>
          </div>
        </div>

        <div class="plug-section">
          <div class="plug-section-head">
            <span class="plug-section-title">界面</span>
            <span v-if="selected.has_ui" class="muted small">schema v{{ selected.schema_version || 1 }}</span>
          </div>
          <template v-if="selected.has_ui">
            <el-alert v-if="!selected.enabled" class="plug-alert" type="warning" :closable="false" show-icon
                      title="插件已停用，界面暂时只读" />
            <el-alert v-else-if="schemaWarn" class="plug-alert" type="warning" :closable="false" show-icon
                      :title="schemaWarn" />
            <el-skeleton v-if="schemaLoading" :rows="6" animated />
            <template v-else-if="schema">
              <el-segmented v-if="nav.length > 1" v-model="cat" :options="navOptions" size="small" class="plug-cats" />
              <PluginCards
                v-if="cards.length"
                :key="selected.id + '@' + (selected.active_version || selected.version || '') + '#' + cat"
                :cards="cards"
                devid="local"
                :plugin-id="selected.id"
                :is-local="true"
                :write-ops="writeOps"
                :can-write="selected.enabled"
                :available="selected.enabled"
                :transport="transport"
                @loaded="onPluginLoaded"
              />
              <el-empty v-else description="该插件没有提供界面" :image-size="54" />
            </template>
          </template>
          <el-empty v-else description="该插件没有提供界面（只有接口）" :image-size="54" />
        </div>
      </template>
    </el-drawer>

    <el-drawer v-model="docOpen" :title="'说明 · ' + (docTitle || '')" :size="isPhone ? '100%' : '640px'">
      <MarkdownView v-if="docText" :source="docText" />
      <el-empty v-else description="该插件没有提供说明文档" :image-size="54" />
    </el-drawer>

    <el-dialog v-model="installOpen" title="安装插件" :width="isPhone ? '94%' : '560px'">
      <el-form label-width="84px" @submit.prevent>
        <el-form-item label="插件包">
          <el-upload
            v-model:file-list="fileList"
            drag
            class="w-full"
            :auto-upload="false"
            :limit="1"
            accept=".so,.tar.gz,.tgz,.gz"
            :on-change="onFileChange"
            :on-remove="onFileRemove"
            :on-exceed="onExceed"
          >
            <div class="plug-upload-tip">把插件包（.tar.gz 或 .so）拖到这里，或<em>点击选择</em></div>
            <template #tip>
              <div class="muted small">安装包会由客户端校验 id / 架构 / kind（client）/ 宿主版本</div>
            </template>
          </el-upload>
        </el-form-item>
        <el-form-item label="本机路径">
          <el-input v-model="installPath" placeholder="或填写本机插件包路径，如 /tmp/client-netprobe.tar.gz" clearable />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="installOpen = false">取消</el-button>
        <el-button type="primary" :loading="installBusy" @click="submitInstall">安装</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Refresh, Upload } from '@element-plus/icons-vue'
import { pluginApi } from '../api.js'
import { useVisiblePoll } from '@/shared/useVisiblePoll.js'
import { usePaged } from '@/shared/usePaged.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { timeShort } from '@/shared/utils.js'
import PluginCards from '@/components/plugin/PluginCards.vue'
import MarkdownView from '@/components/MarkdownView.vue'
import { schemaNote } from '@/shared/plugin-schema.js'

const { isPhone } = useBreakpoint()

const plugins = ref([])
const loading = ref(false)
const refreshing = ref(false)
const loadError = ref('')
const busy = reactive({})
const { page, per, total, rows } = usePaged(plugins, { per: 10 })

const drawer = ref(false)
const selectedId = ref('')
const schema = ref(null)
const schemaVer = ref(0)
const schemaLoading = ref(false)
const cat = ref('')
let schemaSeq = 0

const docOpen = ref(false)
const docText = ref('')
const docTitle = ref('')

const installOpen = ref(false)
const installPath = ref('')
const installFile = ref(null)
const fileList = ref([])
const installBusy = ref(false)

const selected = computed(() => plugins.value.find((p) => p.id === selectedId.value) || null)

const nav = computed(() => {
  const sc = schema.value
  if (!sc) return []
  if (Array.isArray(sc.nav)) return sc.nav
  if (Array.isArray(sc.cards)) return [{ id: 'main', label: sc.title || '界面', cards: sc.cards }]
  return []
})
const navOptions = computed(() => nav.value.map((g) => ({ label: g.label || g.id, value: g.id })))
const cards = computed(() => {
  const g = nav.value.find((x) => x.id === cat.value) || nav.value[0]
  return (g && Array.isArray(g.cards)) ? g.cards : []
})
const schemaWarn = computed(() => schemaNote(schemaVer.value))
const writeOps = computed(() => ((selected.value && selected.value.ops) || [])
  .filter((o) => o.write).map((o) => o.name))

const transport = {
  call: (pluginId, op, params) => pluginApi.call(pluginId, op, params),
}

function stateOf(p) {
  if (p.error) return { label: '异常', type: 'warning' }
  if (!p.enabled) return { label: '已停用', type: 'info' }
  if (p.loaded) return { label: '已加载', type: 'success' }
  return { label: '待命', type: 'info' }
}

function fmtIdle(ms) {
  const n = Math.max(0, Number(ms) || 0)
  if (n < 1000) return n + ' ms'
  const s = Math.floor(n / 1000)
  if (s < 60) return s + ' 秒'
  const m = Math.floor(s / 60)
  if (m < 60) return m + ' 分钟'
  const h = Math.floor(m / 60)
  return h + ' 小时'
}

async function load(silent) {
  if (!silent) loading.value = true
  try {
    const r = await pluginApi.list()
    plugins.value = r.items || []
    loadError.value = ''
  } catch (e) {
    loadError.value = e.message || '请求失败'
  } finally {
    loading.value = false
  }
}

useVisiblePoll(() => load(true), 3000)

async function rescan() {
  if (refreshing.value) return
  refreshing.value = true
  try {
    const r = await pluginApi.rescan()
    plugins.value = r.items || []
    loadError.value = ''
    if (selectedId.value) await loadSchema()
  } catch (e) {
    loadError.value = e.message || '请求失败'
  } finally {
    refreshing.value = false
  }
}

async function loadSchema() {
  const p = selected.value
  const seq = ++schemaSeq
  schema.value = null
  schemaVer.value = 0
  if (!p || !p.has_ui) return
  schemaLoading.value = true
  try {
    const r = await pluginApi.schema(p.id)
    if (seq !== schemaSeq) return
    schemaVer.value = r.schema_version || 0
    schema.value = r.schema || {}
    if (!nav.value.some((g) => g.id === cat.value)) cat.value = (nav.value[0] && nav.value[0].id) || ''
  } catch (e) {
    if (seq === schemaSeq) loadError.value = e.message || '读取界面失败'
  } finally {
    if (seq === schemaSeq) schemaLoading.value = false
  }
}

function openPlugin(p) {
  selectedId.value = p.id
  cat.value = ''
  docOpen.value = false
  drawer.value = true
  loadSchema()
}

function onDrawerClosed() {
  selectedId.value = ''
  schemaSeq++
  schema.value = null
  schemaLoading.value = false
}

function onPluginLoaded() {
  load(true)
}

watch(() => {
  const p = selected.value
  return p ? p.id + '@' + (p.active_version || p.version || '') : ''
}, (v, old) => {
  if (!v || !old || v === old || !drawer.value) return
  cat.value = ''
  loadSchema()
})

async function doAction(p, action, version) {
  if (!p || busy[p.id]) return
  const labels = {
    enable: '已启用', disable: '已停用', load: '已加载', unload: '已卸载', reload: '已重载',
    rollback: '已回滚', activate: '已切换版本', delete_version: '已删除版本', remove: '已移除',
  }
  busy[p.id] = true
  try {
    if (action === 'delete_version' || action === 'remove') {
      const msg = action === 'remove' ? '移除插件 ' + p.id + ' 的全部版本？' : '删除版本 ' + version + '？'
      await ElMessageBox.confirm(msg, '确认', { type: 'warning' })
    }
    await pluginApi.action(p.id, action, version)
    ElMessage.success(labels[action] || '已完成')
    if (action === 'remove') {
      drawer.value = false
      selectedId.value = ''
    }
    await load(true)
    if (drawer.value && selected.value) await loadSchema()
  } catch (e) {
    if (e === 'cancel' || e === 'close') return
    ElMessage.error(e.message || '操作失败')
  } finally {
    busy[p.id] = false
  }
}

function removePlugin(p) {
  doAction(p, 'remove')
}

async function openDoc() {
  const p = selected.value
  if (!p) return
  try {
    const r = await pluginApi.doc(p.id)
    docText.value = r.doc || ''
    docTitle.value = p.name || p.id
    docOpen.value = true
  } catch (e) {
    ElMessage.error(e.message || '读取说明失败')
  }
}

function openInstall() {
  installPath.value = ''
  installFile.value = null
  fileList.value = []
  installOpen.value = true
}

function onFileChange(f, files) {
  installFile.value = f.raw || null
  fileList.value = files.slice(-1)
}

function onFileRemove() {
  installFile.value = null
  fileList.value = []
}

function onExceed() {
  ElMessage.warning('一次只能安装一个插件包')
}

function readBase64(file) {
  return new Promise((resolve, reject) => {
    const fr = new FileReader()
    fr.onload = () => {
      const s = String(fr.result || '')
      const i = s.indexOf(',')
      resolve(i >= 0 ? s.slice(i + 1) : s)
    }
    fr.onerror = () => reject(new Error('读取插件包失败'))
    fr.readAsDataURL(file)
  })
}

async function submitInstall() {
  if (installBusy.value) return
  let payload
  if (installFile.value) {
    if (installFile.value.size > 64 * 1024 * 1024) {
      ElMessage.warning('插件包不能超过 64MB')
      return
    }
    payload = { name: installFile.value.name, data: await readBase64(installFile.value) }
  } else if (installPath.value.trim()) {
    payload = { path: installPath.value.trim() }
  } else {
    ElMessage.warning('请选择插件包或填写本机路径')
    return
  }
  installBusy.value = true
  try {
    const r = await pluginApi.install(payload)
    const d = r.data || {}
    ElMessage.success('已安装 ' + (d.id || '插件') + (d.version ? ' ' + d.version : ''))
    installOpen.value = false
    installFile.value = null
    fileList.value = []
    installPath.value = ''
    await load(true)
    if (drawer.value && selected.value) await loadSchema()
  } catch (e) {
    ElMessage.error(e.message || '安装失败')
  } finally {
    installBusy.value = false
  }
}
</script>

<style scoped>
.panel-head { flex-wrap: wrap; gap: 8px; }
.head-main { display: flex; align-items: baseline; gap: 10px; flex-wrap: wrap; }
.head-main h2 { margin: 0; font-size: 16px; }
.plug-name { display: flex; align-items: center; gap: 6px; }
.plug-acts { display: flex; align-items: center; justify-content: flex-end; gap: 2px; flex-wrap: wrap; }
.plug-acts .el-button + .el-button { margin-left: 4px; }
.plug-detail-head { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 12px; }
.plug-desc { margin-bottom: 12px; }
.plug-alert { margin: 10px 0; }
.plug-ops { display: flex; flex-wrap: wrap; gap: 6px; }
.plug-section { margin-top: 16px; }
.plug-section-head { display: flex; align-items: center; justify-content: space-between; gap: 8px; margin-bottom: 8px; }
.plug-section-title { font-weight: 600; font-size: 13px; }
.plug-ver-row { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; padding: 6px 0; border-bottom: 1px solid var(--el-border-color-extra-light); }
.plug-ver-row:last-child { border-bottom: 0; }
.plug-cats { margin-bottom: 10px; }
.plug-upload-tip { font-size: 13px; color: var(--el-text-color-regular); line-height: 1.8; }
.plug-upload-tip em { color: var(--el-color-primary); font-style: normal; }
</style>

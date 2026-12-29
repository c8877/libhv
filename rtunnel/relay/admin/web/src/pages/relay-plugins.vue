<template>
  <section v-if="!selected" class="panel">
    <div class="panel-head relay-head">
      <h2>{{ route.meta.title }}</h2>
      <span v-if="!loading && !error" class="muted">{{ items.length }} 个已安装</span>
      <span class="spacer" />
      <el-button @click="router.push(market)">浏览 Relay 插件市场</el-button>
      <el-button :loading="loading" @click="load">刷新</el-button>
    </div>
    <p class="muted relay-lead">使用和管理安装在当前 Relay 上的插件。市场版本不代表本机正在使用的版本。</p>
    <AsyncState :loading="loading" :error="error" error-title="无法读取 Relay 本机插件"
                :empty="!items.length || !!selectedId"
                :empty-text="selectedId ? '本机未安装该插件' : '当前 Relay 尚未安装插件'"
                :empty-hint="selectedId ? '该插件可能已被移除。' : '可在 Relay 插件市场选择版本并安装到本机。'" @retry="load">
      <template #action>
        <el-button v-if="selectedId" size="small" @click="router.replace({ query: {} })">返回已安装插件</el-button>
      </template>
      <div ref="tableWrap" class="table-wrap" tabindex="0" role="region" aria-label="已安装插件，方向键选行，回车打开功能"
           @keydown.self="onTableKey">
        <el-table :data="rows" row-key="id" highlight-current-row :current-row-key="focusedId || rows[0]?.id"
                  size="small" @current-change="(row) => focusedId = row?.id || ''">
          <el-table-column label="插件" min-width="154">
            <template #default="{ row }">
              <div class="relay-name">{{ row.name || row.id }}</div>
              <div class="mono muted relay-id">{{ row.id }}</div>
              <div v-if="isPhone" class="relay-row-meta">
                <span class="mono">{{ row.active_version || row.version || '—' }}</span>
                <el-tag size="small" effect="plain" disable-transitions :type="row.status.type">{{ row.status.label }}</el-tag>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="活动版本" width="126">
            <template #default="{ row }"><span class="mono">{{ row.active_version || row.version || '—' }}</span></template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="运行状态" width="126">
            <template #default="{ row }"><el-tag size="small" effect="plain" disable-transitions :type="row.status.type">{{ row.status.label }}</el-tag></template>
          </el-table-column>
          <el-table-column label="操作" width="104">
            <template #default="{ row }">
              <router-link class="relay-link" :to="{ query: { plugin: row.id } }">打开功能</router-link>
            </template>
          </el-table-column>
        </el-table>
      </div>
      <div v-if="total > per" class="list-pager">
        <el-pagination v-model:current-page="page" :page-size="per" :total="total" background
                       :small="isPhone" :pager-count="isPhone ? 3 : 7" layout="prev, pager, next" />
      </div>
    </AsyncState>
  </section>
  <template v-else>
    <section class="panel">
      <div class="panel-head relay-head">
        <el-button text class="relay-back" @click="router.push({ query: {} })"><el-icon><ArrowLeft /></el-icon>返回已安装插件</el-button>
        <h2>{{ selected.name || selected.id }}</h2>
        <el-tag size="small" effect="plain" disable-transitions>Relay 本机</el-tag>
        <span class="mono muted relay-id">{{ selected.id }}</span>
      </div>
      <p v-if="selected.description" class="muted relay-lead">{{ selected.description }}</p>
      <AsyncState v-if="error" :error="error" error-title="无法刷新 Relay 本机状态" compact @retry="load" />
    </section>
    <section class="panel">
      <RelayPluginRuntime :key="selected.id" :item="selected" @refresh="load" />
    </section>
  </template>
</template>

<script setup>
import { computed, nextTick, onMounted, ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import AsyncState from '@/components/AsyncState.vue'
import RelayPluginRuntime from '@/components/plugin/RelayPluginRuntime.vue'
import { Api } from '@/shared/api.js'
import { relayPluginStatus } from '@/shared/plugin-actions.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { usePaged } from '@/shared/usePaged.js'

const router = useRouter()
const route = useRoute()
const { isPhone } = useBreakpoint()
const market = { path: '/plugins', query: { view: 'market', tab: 'relay', sub: 'repo' } }
const items = ref([])
const loading = ref(true)
const error = ref('')
const selectedId = computed(() => typeof route.query.plugin === 'string' ? route.query.plugin : '')
const selected = computed(() => items.value.find((it) => it.id === selectedId.value))
const list = computed(() => items.value.map((it) => ({ ...it, status: relayPluginStatus(it) })))
const { page, per, total, rows } = usePaged(list)
const tableWrap = ref(null)
const focusedId = ref('')

function onTableKey(e) {
  if (!rows.value.length) return
  const index = Math.max(0, rows.value.findIndex((r) => r.id === focusedId.value))
  if (e.key === 'Enter') {
    e.preventDefault()
    router.push({ query: { plugin: rows.value[index].id } })
  } else if (e.key === 'ArrowUp' || e.key === 'ArrowDown') {
    e.preventDefault()
    const next = Math.max(0, Math.min(rows.value.length - 1, index + (e.key === 'ArrowUp' ? -1 : 1)))
    focusedId.value = rows.value[next].id
    nextTick(() => tableWrap.value?.querySelector('tr.current-row')?.scrollIntoView({ block: 'nearest' }))
  }
}

let loadSeq = 0
async function load() {
  const seq = ++loadSeq
  error.value = ''
  loading.value = true
  try {
    const r = await Api.get('/api/v1/relay-plugins')
    if (seq !== loadSeq) return
    if (!Array.isArray(r?.items)) throw new Error('宿主未返回插件列表')
    items.value = r.items
  } catch (e) {
    if (seq === loadSeq) error.value = e.message
  } finally {
    if (seq === loadSeq) loading.value = false
  }
}
onMounted(load)
</script>

<style scoped>
.relay-head { flex-wrap: wrap; }
.relay-head h2 { white-space: normal; overflow-wrap: anywhere; }
.relay-head .el-button + .el-button { margin-left: 0; }
.relay-back { padding-left: 0; }
.relay-lead { margin: 0 0 12px; }
.relay-name { font-weight: 600; }
.relay-id { font-size: 12px; overflow-wrap: anywhere; }
.relay-row-meta { display: flex; align-items: center; flex-wrap: wrap; gap: 6px; margin-top: 4px; }
.relay-link { color: var(--el-color-primary); font-weight: 500; }
.relay-link:hover { text-decoration: underline; }
</style>

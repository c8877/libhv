<template>
  <div class="nm-wrap">
    <el-alert
      v-if="nmapCap === 0"
      type="warning"
      :closable="false"
      show-icon
      class="nm-alert"
      title="这台设备上没有 nmap"
      description="用设备上的包管理器安装 nmap（apt-get install nmap / opkg install nmap / apk add nmap）后重开本页。主机发现和端口扫描也可以先用「接入新主机」里的内置扫描。"
    />

    <el-form ref="formRef" :model="form" :rules="rules" label-width="122px" class="nm-form" @submit.prevent>
      <div class="nm-grid">
        <el-form-item
          v-for="f in fields"
          :key="f.key"
          :label="f.label"
          :prop="f.key"
          :class="f.span === 'full' ? 'nm-full' : ''"
        >
          <div class="ai-fld">
            <el-radio-group v-if="f.type === 'radio'" v-model="form[f.key]" size="small">
              <el-radio-button v-for="o in f.options" :key="o.value" :value="o.value">
                {{ o.label }}
              </el-radio-button>
            </el-radio-group>

            <el-select v-else-if="f.type === 'select'" v-model="form[f.key]" class="nm-control">
              <el-option v-for="o in f.options" :key="o.value" :value="o.value" :label="o.label" />
            </el-select>

            <el-input
              v-else-if="f.type === 'input'"
              v-model="form[f.key]"
              class="nm-control"
              :placeholder="f.placeholder || ''"
            />

            <el-input-number
              v-else-if="f.type === 'number'"
              v-model="form[f.key]"
              class="nm-control"
              :min="f.min"
              :max="f.max"
              :step="f.step || 1"
              controls-position="right"
            />

            <el-switch v-else-if="f.type === 'switch'" v-model="form[f.key]" />

            <el-checkbox-group v-else-if="f.type === 'checkbox-group'" v-model="form[f.key]" class="nm-checks">
              <el-checkbox v-for="o in f.options" :key="o.value" :value="o.value">
                {{ o.label }}
                <span class="nm-opt-hint">{{ o.hint }}</span>
              </el-checkbox>
            </el-checkbox-group>

            <el-slider
              v-else-if="f.type === 'slider'"
              v-model="form[f.key]"
              class="nm-slider"
              :min="f.min"
              :max="f.max"
              :step="f.step || 1"
              :marks="f.marks"
              :show-stops="!!f.marks || !!f.showStops"
            />

            <AiAssist v-if="aiReady && aiFieldAssist(f)" mode="field" form-key="device.nmap.scan"
                      :fields="aiFields" :values="aiValues" :context="aiContext"
                      :focus="f.key" @apply="applyAi" />
          </div>
          <div v-if="f.hint" class="nm-hint">{{ f.hint }}</div>
        </el-form-item>
      </div>

      <div class="nm-run">
        <AiAssist v-if="aiReady" mode="form" form-key="device.nmap.scan"
                  :fields="aiFields" :values="aiValues" :context="aiContext" @apply="applyAi" />
        <el-button type="primary" :loading="running" :disabled="nmapCap === 0" @click="run">
          {{ running ? '扫描中… ' + elapsed + 's' : '开始扫描' }}
        </el-button>
        <span class="nm-scenario-hint">{{ scenario.hint }}</span>
        <span class="spacer" />
        <el-button v-if="running" link type="primary" @click="stopWaiting">停止等待</el-button>
      </div>
      <div class="nm-preview">
        <span class="muted">预览</span>
        <code class="mono">{{ preview }}</code>
        <el-button link size="small" @click="copy(preview)">复制</el-button>
      </div>
    </el-form>

    <el-alert v-if="error" :title="error" type="error" :closable="false" show-icon class="nm-alert" />

    <template v-if="result">
      <div class="nm-sum">
        <el-tag size="small" effect="plain">{{ profileLabel }}</el-tag>
        <span><b>{{ result.hosts_up || 0 }}</b> 台在线</span>
        <span><b>{{ openPorts }}</b> 个开放端口</span>
        <span class="muted">{{ result.duration_ms || 0 }} ms</span>
        <span class="muted">{{ result.target }}</span>
        <span class="spacer" />
        <el-switch v-if="!isDiscover" v-model="onlyOpen" size="small" active-text="只看开放" />
        <el-button size="small" :disabled="!result.text" @click="copy(result.text)">复制原始输出</el-button>
      </div>

      <el-alert
        v-if="result.truncated"
        type="warning"
        :closable="false"
        show-icon
        class="nm-alert"
        title="输出过大，原始文本已截断；表格只包含能解析的主机与端口。"
      />

      <el-table :data="hostRows" row-key="host" size="small" class="nm-table" empty-text="没有扫到主机">
        <el-table-column type="expand">
          <template #default="{ row }">
            <div class="nm-ports">
              <el-table v-if="row.ports.length" :data="row.ports" size="small">
                <el-table-column label="端口" width="90">
                  <template #default="{ row: p }"><span class="mono">{{ p.port }}</span></template>
                </el-table-column>
                <el-table-column label="协议" width="80">
                  <template #default="{ row: p }"><span class="mono muted">{{ p.proto }}</span></template>
                </el-table-column>
                <el-table-column label="状态" width="100">
                  <template #default="{ row: p }">
                    <el-tag size="small" :type="stateTag(p.state)" effect="plain">{{ p.state }}</el-tag>
                  </template>
                </el-table-column>
                <el-table-column label="服务" width="140">
                  <template #default="{ row: p }"><span class="mono">{{ p.service || '—' }}</span></template>
                </el-table-column>
                <el-table-column label="版本" min-width="220">
                  <template #default="{ row: p }">
                    <span class="mono muted nm-wrap-text">{{ p.version || '—' }}</span>
                  </template>
                </el-table-column>
              </el-table>
              <div v-else class="muted nm-noports">
                {{ isDiscover ? '主机发现不扫端口' : '没有端口信息' }}
              </div>
            </div>
          </template>
        </el-table-column>
        <el-table-column label="主机" min-width="180">
          <template #default="{ row }">
            <span class="mono">{{ row.host }}</span>
            <span v-if="row.name" class="muted nm-name">{{ row.name }}</span>
          </template>
        </el-table-column>
        <el-table-column label="状态" width="90">
          <template #default="{ row }">
            <el-tag size="small" :type="row.state === 'up' ? 'success' : 'info'" effect="plain">
              {{ row.state || 'up' }}
            </el-tag>
          </template>
        </el-table-column>
        <el-table-column label="系统" min-width="170">
          <template #default="{ row }">
            <span class="muted nm-wrap-text">{{ row.os || '—' }}</span>
          </template>
        </el-table-column>
        <el-table-column label="开放端口" width="100" sortable :sort-method="(a, b) => a.openCount - b.openCount">
          <template #default="{ row }"><b v-if="row.openCount">{{ row.openCount }}</b><span v-else class="muted">0</span></template>
        </el-table-column>
        <el-table-column v-if="canWrite" label="操作" width="100" align="right">
          <template #default="{ row }">
            <el-button v-if="row.hasSsh" size="small" @click="$emit('deploy', { host: row.host, port: 22 })">
              接入
            </el-button>
            <span v-else class="muted">—</span>
          </template>
        </el-table-column>
      </el-table>

      <div v-if="hiddenHosts" class="nm-hidden muted">
        已隐藏 {{ hiddenHosts }} 台没有开放端口的主机（关掉「只看开放」可显示）
      </div>

      <el-collapse class="nm-raw-box">
        <el-collapse-item title="原始输出 + 实际命令" name="raw">
          <div class="nm-cmd">
            <span class="muted">命令</span>
            <code class="mono">{{ result.command || '—' }}</code>
            <el-button v-if="result.command" link size="small" @click="copy(result.command)">复制</el-button>
          </div>
          <pre class="nm-raw mono">{{ result.text || '（没有文本输出）' }}</pre>
        </el-collapse-item>
      </el-collapse>
    </template>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { SCENARIO_MAP, buildPreview, defaultsFor } from '@/shared/nmap-scenarios.js'
import AiAssist from '@/components/AiAssist.vue'
import { applyAssist, noteAssistSubmit } from '@/shared/ai-assist.js'

const props = defineProps({
  devid: { type: String, default: '' },
  target: { type: String, default: '' },
  profile: { type: String, required: true },
  nmapCap: { type: Number, default: -1 },
  canWrite: { type: Boolean, default: false },
})

defineEmits(['deploy'])

const scenario = computed(() => SCENARIO_MAP[props.profile] || { id: props.profile, label: props.profile, hint: '', fields: [] })
const profileLabel = computed(() => scenario.value.label)
const isDiscover = computed(() => props.profile === 'discover')

const form = reactive(defaultsFor(props.profile))
const formRef = ref(null)
const fields = computed(() => (scenario.value.fields || []).filter((f) => !f.showIf || f.showIf(form)))
const rules = computed(() => {
  const out = {}
  for (const f of scenario.value.fields || []) {
    if (f.rule) out[f.key] = f.rule
  }
  return out
})
const preview = computed(() => buildPreview(props.profile, form, props.target))

// ---------------------------------------------------------------- AI 参数建议
// 字段定义直接取当前场景：这张表没有固定字段，提示词库里那一行 fields 是空的，
// 页面把「现在能调的参数」连同类型、候选值、范围一起发给模型，和校验层用同一份定义。
const aiReady = computed(() => can('ai.chat'))
const aiFields = computed(() => fields.value.map((f) => {
  const o = { key: f.key, label: f.label, hint: f.hint || '' }
  if (f.type === 'number' || f.type === 'slider') {
    o.type = 'int'
    if (f.min != null) o.min = f.min
    if (f.max != null) o.max = f.max
  } else if (f.type === 'switch') {
    o.type = 'bool'
  } else if (f.type === 'checkbox-group') {
    o.type = 'list'
    o.options = f.options.map((x) => String(x.value))
  } else if (f.type === 'radio' || f.type === 'select') {
    o.type = 'enum'
    o.options = f.options.map((x) => String(x.value))
    o.hint = f.options.map((x) => x.value + '=' + x.label + (x.hint ? '(' + x.hint + ')' : '')).join('；')
  } else {
    o.type = 'text'
  }
  return o
}))
const aiOpts = computed(() => {
  const out = { ints: [], bools: [], arrays: [], arrayOptions: {}, clamp: {} }
  for (const f of fields.value) {
    if (f.type === 'number' || f.type === 'slider') {
      out.ints.push(f.key)
      if (f.min != null) out.clamp[f.key] = [f.min, f.max]
    } else if (f.type === 'switch') {
      out.bools.push(f.key)
    } else if (f.type === 'checkbox-group') {
      out.arrays.push(f.key)
      out.arrayOptions[f.key] = f.options.map((x) => String(x.value))
    }
  }
  return out
})
const aiValues = computed(() => {
  const o = {}
  for (const f of fields.value) {
    const v = form[f.key]
    o[f.key] = Array.isArray(v) ? v.join(',') : String(v ?? '')
  }
  return o
})
const aiContext = computed(() => ({
  scenario: { id: props.profile, label: scenario.value.label, hint: scenario.value.hint },
  target: props.target,
  nmap_installed: props.nmapCap !== 0,
}))

// nmap 这张表全是参数，选哪个本身就是判断：除了开关（用户一眼能定）都挂 ✦。
// 固定选项在这里不是"随便选一个"，而是"按意图挑一个"——扫描方式、端口范围、
// 脚本分类都要看用户要干什么，所以不能像别的表那样交给控件。
function aiFieldAssist(f) {
  return f.type !== 'switch'
}

function applyAi(r) {
  const { applied } = applyAssist(form, r, aiOpts.value)
  if (applied) ElMessage.success('已填入参数，核对命令预览后再点「开始扫描」')
}

const running = ref(false)
const elapsed = ref(0)
const error = ref('')
const result = ref(null)
const onlyOpen = ref(true)
let timer = null
let stopped = false

function stopTimer() {
  if (timer) clearInterval(timer)
  timer = null
}

function stopWaiting() {
  // 只是不再等这条请求；设备端的 nmap 会按自己的超时结束
  stopped = true
  running.value = false
  stopTimer()
  ElMessage.info('已停止等待，扫描可能仍在设备上运行')
}

function stateTag(s) {
  if (s === 'open') return 'success'
  if (s === 'filtered') return 'warning'
  return 'info'
}

async function run() {
  if (running.value) return
  const target = (props.target || '').trim()
  if (!target) {
    ElMessage.warning('先在顶部填目标网段，例如 192.168.1.0/24')
    return
  }
  const ok = await formRef.value.validate().catch(() => false)
  if (!ok) return
  noteAssistSubmit('device.nmap.scan', form)
  error.value = ''
  result.value = null
  stopped = false
  running.value = true
  elapsed.value = 0
  stopTimer()
  timer = setInterval(() => {
    elapsed.value += 1
  }, 1000)
  try {
    // script_names 在表单里是逗号分隔的字符串，协议要数组
    const names = String(form.script_names || '')
      .split(',')
      .map((x) => x.trim())
      .filter(Boolean)
    const r = await Api.post(`/api/v1/agents/${encodeURIComponent(props.devid)}/nmap`, {
      target,
      profile: props.profile,
      ...form,
      script_names: names,
    })
    if (stopped) return
    if (!r || r.ok === false) {
      // 失败时不显示 0 台在线的摘要，避免被当成“扫完了但没结果”
      error.value = (r && r.error) || '扫描失败'
      result.value = null
    }
    else {
      result.value = r
    }
  } catch (e) {
    if (!stopped) error.value = e.message
  } finally {
    if (!stopped) running.value = false
    stopTimer()
  }
}

async function copy(text) {
  if (!text) return
  try {
    await navigator.clipboard.writeText(String(text))
    ElMessage.success('已复制')
  } catch (e) {
    ElMessage.error('复制失败：' + e.message)
  }
}

const hosts = computed(() => (result.value && result.value.hosts) || [])
const openPorts = computed(() => {
  let n = 0
  for (const h of hosts.value) {
    for (const p of h.ports || []) if (p.state === 'open') ++n
  }
  return n
})
const hostRows = computed(() => {
  const rows = []
  for (const h of hosts.value) {
    const ports = h.ports || []
    const openCount = ports.filter((p) => p.state === 'open').length
    if (onlyOpen.value && !isDiscover.value && openCount === 0) continue
    rows.push({
      ...h,
      ports: onlyOpen.value && !isDiscover.value ? ports.filter((p) => p.state === 'open') : ports,
      openCount,
      hasSsh: ports.some((p) => p.port === 22 && p.state === 'open'),
    })
  }
  return rows
})
const hiddenHosts = computed(() => {
  if (!onlyOpen.value || isDiscover.value) return 0
  return hosts.value.length - hostRows.value.length
})

onBeforeUnmount(stopTimer)
</script>

<style scoped>
.nm-wrap { display: flex; flex-direction: column; gap: 12px; }
.nm-alert { margin: 0; }
.nm-form { margin-top: 2px; }
.nm-grid {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(420px, 1fr));
  gap: 2px 22px;
}
.nm-full { grid-column: 1 / -1; }
.nm-control { width: 100%; }
.nm-slider { padding: 0 8px 12px; }
.nm-hint { flex: 0 0 100%; margin-top: 2px; line-height: 1.5; font-size: 12px; color: var(--el-text-color-secondary); }
.nm-checks { display: flex; flex-wrap: wrap; gap: 2px 4px; }
.nm-opt-hint { margin-left: 4px; color: var(--el-text-color-placeholder); font-size: 12px; }
.nm-run { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; margin-top: 4px; }
.nm-scenario-hint { color: var(--el-text-color-secondary); font-size: 12.5px; }
.nm-preview {
  display: flex; align-items: center; gap: 8px; margin-top: 10px; padding: 7px 10px;
  background: var(--el-fill-color-light); border-radius: 6px; overflow: hidden;
}
.nm-preview code { flex: 1; font-size: 12px; white-space: nowrap; overflow: auto; color: var(--el-text-color-regular); }
.nm-sum {
  display: flex; align-items: center; gap: 14px; flex-wrap: wrap;
  padding: 9px 12px; background: var(--el-fill-color-light); border-radius: 6px; font-size: 12.5px;
}
.nm-sum b { font-size: 14px; }
.nm-table { width: 100%; }
.nm-name { margin-left: 8px; font-size: 12px; }
.nm-wrap-text { word-break: break-word; }
.nm-ports { padding: 4px 12px 8px 48px; }
.nm-noports { padding: 6px 0; font-size: 12.5px; }
.nm-hidden { font-size: 12px; }
.nm-raw-box { border-top: 1px solid var(--el-border-color-lighter); }
.nm-cmd { display: flex; align-items: center; gap: 10px; margin-bottom: 8px; }
.nm-cmd code { flex: 1; font-size: 12px; word-break: break-all; }
.nm-raw {
  margin: 0; max-height: 340px; overflow: auto; padding: 10px 12px; font-size: 12px;
  line-height: 1.6; background: var(--el-fill-color-light); border-radius: 6px;
  white-space: pre-wrap; word-break: break-word;
}
</style>

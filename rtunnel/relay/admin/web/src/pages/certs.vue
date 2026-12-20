<template>
  <div>
    <div class="panel">
      <div class="panel-head">
        <h2>签发证书</h2>
        <span class="spacer" />
        <el-button :loading="loading" @click="load">刷新台账</el-button>
      </div>

      <el-tabs v-model="tab" class="gen-tabs">
        <!-- 自动：只选设备，其余用安全默认值 -->
        <el-tab-pane label="自动" name="auto">
          <el-form ref="autoRef" :model="auto" :rules="autoRules" class="auto-form"
                   label-position="top" @submit.prevent>
            <el-form-item label="设备" prop="devid">
              <el-select v-model="auto.devid" filterable allow-create default-first-option
                         placeholder="选择设备，或直接输入 devid / 主机名" class="auto-dev">
                <el-option v-for="d in devices" :key="d.devid"
                           :label="d.name ? d.name + ' · ' + d.devid : d.devid"
                           :value="d.devid" />
              </el-select>
            </el-form-item>
            <el-form-item class="auto-go">
              <el-button type="primary" :loading="issuing" @click="doAuto">签发设备证书</el-button>
            </el-form-item>
          </el-form>
          <div class="muted auto-hint">
            EC P-256 · clientAuth · 90 天；CN 和 SAN 都用设备 ID，签完直接下载 crt / key / CA。
          </div>
        </el-tab-pane>

        <!-- 手动：所有签发参数都做成控件 -->
        <el-tab-pane label="手动" name="manual">
          <el-form ref="manualRef" :model="manual" :rules="manualRules" class="manual-form"
                   label-position="top" @submit.prevent>
            <el-form-item label="用途" prop="role">
              <el-radio-group v-model="manual.role" @change="onRoleChange">
                <el-radio-button value="device">设备</el-radio-button>
                <el-radio-button value="user">用户</el-radio-button>
                <el-radio-button value="server">服务端</el-radio-button>
              </el-radio-group>
            </el-form-item>

            <el-form-item label="CN（主题名）" prop="cn">
              <el-input v-model="manual.cn" maxlength="64" show-word-limit
                        placeholder="例如 PILE-000200 或 relay.example.com">
                <template v-if="aiReady" #suffix>
                  <AiAssist mode="field" form-key="certs.manual.issue" :values="certAiValues"
                            :context="certAiContext" focus="cn" @apply="applyCertAssist" />
                </template>
              </el-input>
            </el-form-item>

            <el-form-item label="有效期" prop="days" class="span-2">
              <div class="ai-fld">
                <el-slider v-model="manual.days" :min="1" :max="3650" :step="1" show-input
                           :marks="{ 30: '30 天', 90: '90 天', 365: '1 年', 1825: '5 年' }" />
                <AiAssist v-if="aiReady" mode="field" form-key="certs.manual.issue"
                          :values="certAiValues" :context="certAiContext" focus="days"
                          @apply="applyCertAssist" />
              </div>
            </el-form-item>

            <el-form-item label="密钥算法">
              <el-radio-group v-model="manual.key_type">
                <el-radio-button value="ec">EC</el-radio-button>
                <el-radio-button value="rsa">RSA</el-radio-button>
              </el-radio-group>
            </el-form-item>

            <el-form-item v-if="manual.key_type === 'ec'" label="曲线">
              <el-select v-model="manual.curve">
                <el-option label="P-256（推荐）" value="prime256v1" />
                <el-option label="P-384" value="secp384r1" />
                <el-option label="P-521" value="secp521r1" />
              </el-select>
            </el-form-item>
            <el-form-item v-else label="密钥长度">
              <el-select v-model="manual.key_bits">
                <el-option label="2048 位" :value="2048" />
                <el-option label="3072 位" :value="3072" />
                <el-option label="4096 位" :value="4096" />
              </el-select>
            </el-form-item>

            <el-form-item label="SAN（主题备用名）" prop="sans" class="span-2">
              <div class="san-list">
                <div v-for="(s, i) in manual.sans" :key="i" class="san-row">
                  <el-select v-model="s.type" class="san-type">
                    <el-option label="DNS" value="dns" />
                    <el-option label="IP" value="ip" />
                  </el-select>
                  <el-input v-model="s.value" class="san-val"
                            :placeholder="s.type === 'ip' ? '10.0.0.1 / fe80::1' : 'PILE-000200 / relay.example.com'" />
                  <el-button :disabled="manual.sans.length <= 1" circle plain
                             @click="removeSan(i)">−</el-button>
                </div>
                <el-button plain class="san-add" @click="addSan">添加 SAN</el-button>
              </div>
            </el-form-item>

            <el-form-item label="密钥用途（keyUsage）">
              <el-checkbox-group v-model="manual.key_usage">
                <el-checkbox value="digitalSignature">digitalSignature</el-checkbox>
                <el-checkbox value="keyEncipherment">keyEncipherment</el-checkbox>
                <el-checkbox value="keyAgreement">keyAgreement</el-checkbox>
                <el-checkbox value="dataEncipherment">dataEncipherment</el-checkbox>
              </el-checkbox-group>
            </el-form-item>

            <el-form-item label="扩展用途（extKeyUsage）">
              <el-checkbox-group v-model="manual.eku">
                <el-checkbox value="clientAuth">clientAuth</el-checkbox>
                <el-checkbox value="serverAuth">serverAuth</el-checkbox>
                <el-checkbox value="codeSigning">codeSigning</el-checkbox>
                <el-checkbox value="emailProtection">emailProtection</el-checkbox>
              </el-checkbox-group>
            </el-form-item>

            <el-form-item class="span-2">
              <el-button type="primary" :loading="issuing" @click="doManual">签发</el-button>
              <AiAssist v-if="aiReady" mode="form" form-key="certs.manual.issue"
                        :values="certAiValues" :context="certAiContext" @apply="applyCertAssist" />
              <span class="muted">第一个 DNS SAN（没有则用 CN）会作为台账身份和文件名。</span>
            </el-form-item>
          </el-form>
        </el-tab-pane>

        <!-- CSR：私钥不出设备 -->
        <el-tab-pane label="CSR 签名" name="csr">
          <el-form ref="csrRef" :model="csrForm" :rules="csrRules" @submit.prevent>
            <el-form-item prop="csr" class="csr-item">
              <el-input v-model="csrForm.csr" type="textarea" :rows="6" class="mono"
                        placeholder="粘贴 CSR PEM（设备侧生成，SAN 或 CN 为身份）"
                        @blur="inspectCsr" />
            </el-form-item>
          </el-form>
          <!-- 粘进来就先解析一遍：身份不对的 CSR 不该等到签完才发现 -->
          <div v-if="csrInfo || csrErr" class="csr-hint">
            <template v-if="csrInfo">
              识别到 <b>{{ csrInfo.cn || '（无 CN）' }}</b>
              · {{ csrInfo.key_type === 'rsa' ? 'RSA' : (csrInfo.key_type === 'ec' ? 'EC' : '其他') }}
              {{ csrInfo.key_bits }} 位
              <template v-if="csrInfo.sans && csrInfo.sans.length">
                · SAN {{ csrInfo.sans.map((x) => x.type + ':' + x.value).join('、') }}
              </template>
              <span v-if="!csrInfo.self_signed" class="csr-warn">· 自签名校验未通过，签出来可能不可用</span>
            </template>
            <span v-else class="csr-warn">{{ csrErr }}</span>
          </div>
          <div class="csr-foot">
            <span class="muted">有效期(天)</span>
            <el-input-number v-model="csrForm.days" :min="1" :max="3650" />
            <AiAssist v-if="aiReady" mode="field" form-key="certs.csr.sign"
                      :values="csrAiValues" :context="csrAiContext" @apply="applyCsrAssist" />
            <el-button type="primary" :loading="signing" @click="doSign">签名</el-button>
            <span v-if="signed" class="muted">
              已签发 {{ signed.san }}：
              <el-button link type="primary" @click="downloadPem(signed.san + '.crt', signed.cert)">下载 crt</el-button>
            </span>
          </div>
        </el-tab-pane>
      </el-tabs>
    </div>

    <!-- 签发结果：两种模式共用，私钥只在这一次响应里 -->
    <div v-if="result" class="panel result">
      <div class="panel-head">
        <h2>签发结果</h2>
        <span class="spacer" />
        <el-button text @click="result = null">关闭</el-button>
      </div>
      <div class="result-grid">
        <div><span class="muted">身份</span><b>{{ result.san }}</b></div>
        <div><span class="muted">CN</span>{{ result.cn }}</div>
        <div><span class="muted">序列号</span><code>{{ serial(result.serial) }}</code></div>
        <div><span class="muted">到期</span>{{ expiry(result.expire_ms) }}</div>
      </div>
      <div class="result-actions">
        <el-button type="primary" @click="downloadPem(result.san + '.crt', result.cert)">下载 crt</el-button>
        <el-button v-if="result.key" type="warning" plain
                   @click="downloadPem(result.san + '.key', result.key)">下载 key（仅此一次）</el-button>
        <el-button v-if="result.ca" @click="downloadPem('ca.crt', result.ca)">下载 CA</el-button>
      </div>
      <div class="agent-args">
        <div class="muted">agent 侧参数（等级 2/3）</div>
        <code>{{ agentArgs }}</code>
        <el-button link type="primary" @click="copyArgs">复制</el-button>
      </div>
    </div>

    <div class="panel">
      <div class="panel-head">
        <h2>证书台账</h2>
        <span class="muted">共 {{ list.length }} 张</span>
        <span class="spacer" />
        <el-button v-if="hasCa" @click="downloadCa">下载 CA</el-button>
        <el-input v-model="q" placeholder="搜索 SAN" clearable class="search">
          <template #prefix><el-icon><Search /></el-icon></template>
        </el-input>
      </div>
      <el-table :data="paged" v-loading="loading">
        <el-table-column label="SAN（身份）" :min-width="isPhone ? 150 : 200" prop="san"
                         sortable :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <b :title="row.san">{{ row.san.length > 30 ? row.san.slice(0, 29) + '…' : row.san }}</b>
            <div v-if="isPhone" class="muted">
              {{ roleText(row.role) }} · {{ expiry(row.expire_ms) }}
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="类型" width="90" prop="role"
                         sortable :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">{{ roleText(row.role) }}</template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="序列号" min-width="150" prop="serial"
                         sortable :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <code :title="serial(row.serial)">{{ serial(row.serial) }}</code>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="到期日" min-width="170" prop="expire_ms"
                         sortable :sort-orders="NUM_ORDERS">
          <template #default="{ row }">{{ expiry(row.expire_ms) }}</template>
        </el-table-column>
        <el-table-column label="状态" :width="isPhone ? 90 : 100" prop="status"
                         sortable :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <el-tag :type="certType(row.status)" size="small">{{ certText(row.status) }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column label="操作" width="90">
          <template #default="{ row }">
            <el-button v-if="row.status !== 'revoked'" size="small" type="danger" plain
                       @click="revoke(row)">吊销</el-button>
            <span v-else class="muted">—</span>
          </template>
        </el-table-column>
        <template #empty><el-empty description="暂无证书" :image-size="70" /></template>
      </el-table>

      <div v-if="filtered.length > per" class="list-pager">
        <el-pagination v-model:current-page="page" :page-size="per" :total="filtered.length"
                       layout="prev, pager, next, total" background />
      </div>
    </div>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref, watch } from 'vue'
import { Api } from '@/shared/api.js'
import { usePaged } from '@/shared/usePaged.js'
import { can } from '@/shared/store.js'
import { copyText, downloadBlob } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { NUM_ORDERS, TEXT_ORDERS } from '@/shared/tableSort.js'
import AiAssist from '@/components/AiAssist.vue'
import { applyAssist, noteAssistSubmit } from '@/shared/ai-assist.js'

const { isPhone } = useBreakpoint()

const ID_RE = /^[A-Za-z][A-Za-z0-9._-]{0,63}$/
const tab = ref('auto')
const list = ref([])
const q = ref('')
const loading = ref(false)
const issuing = ref(false)
const signing = ref(false)
const devices = ref([])
const result = ref(null)
const signed = ref(null)
const hasCa = ref(false)

const auto = reactive({ devid: '' })
const autoRef = ref(null)
const autoRules = {
  devid: [
    { required: true, message: '请选择或输入设备', trigger: 'change' },
    { pattern: ID_RE, message: '字母开头，只能包含字母/数字/._-', trigger: 'blur' },
  ],
}

const manual = reactive({
  cn: '',
  role: 'device',
  days: 90,
  key_type: 'ec',
  curve: 'prime256v1',
  key_bits: 2048,
  key_usage: ['digitalSignature'],
  eku: ['clientAuth'],
  sans: [{ type: 'dns', value: '' }],
})
const manualRef = ref(null)

// 没有 AI 权限的账号不显示 ✦（请求也会被拒，这里只是别给空入口）
const aiReady = computed(() => can('ai.chat'))
const certAiValues = computed(() => ({
  cn: manual.cn,
  days: String(manual.days),
  key_type: manual.key_type,
  key_bits: String(manual.key_bits),
}))
// 上下文只带表单里已有的选择，AI 不额外查证书库
const certAiContext = computed(() => ({
  role: manual.role,
  curve: manual.curve,
  sans: (manual.sans || []).filter((x) => x.value).map((x) => ({ type: x.type, value: x.value })),
}))
function applyCertAssist(r) {
  const { applied } = applyAssist(manual, r, {
    ints: ['days', 'key_bits'],
    clamp: { days: [1, 3650], key_bits: [2048, 4096] },
  })
  if (applied) ElMessage.success('已填入建议值，核对 SAN 后点「签发」')
}
const manualRules = {
  cn: [
    { required: true, message: '请填写 CN', trigger: 'blur' },
    { pattern: ID_RE, message: '字母开头，只能包含字母/数字/._-', trigger: 'blur' },
  ],
  days: [{ type: 'number', min: 1, max: 3650, message: '1–3650 天', trigger: 'change' }],
  sans: [{
    validator: (rule, rows, cb) => {
      const filled = (rows || []).filter((x) => x.value && x.value.trim())
      if (!filled.length) return cb(new Error('至少填一个 SAN'))
      const dns = filled.find((x) => x.type === 'dns')
      const identity = dns ? dns.value.trim() : String(manual.cn || '').trim()
      if (!ID_RE.test(identity)) {
        return cb(new Error('第一个 DNS SAN（没有则用 CN）必须是台账身份：字母开头，字母/数字/._-'))
      }
      cb()
    },
    trigger: 'blur',
  }],
}

// days 放在同一个模型里：AI 写回走 applyAssist，字段名和提示词库里的 key 对齐
const csrForm = reactive({ csr: '', days: 30 })
const csrRef = ref(null)
const csrRules = {
  csr: [{ required: true, message: '请粘贴 CSR', trigger: 'blur' }],
}

// 解析 CSR 只为了显示身份和给 AI 上下文；签名仍走 /certs/sign，由后端重新解析
const csrInfo = ref(null)
const csrErr = ref('')
let csrTimer = 0
async function inspectCsr() {
  clearTimeout(csrTimer)
  const text = String(csrForm.csr || '').trim()
  if (!text) {
    csrInfo.value = null
    csrErr.value = ''
    return
  }
  try {
    const r = await Api.post('/api/v1/certs/csr/inspect', { csr: text })
    csrInfo.value = (r && r.data) || null
    csrErr.value = ''
  } catch (e) {
    csrInfo.value = null
    csrErr.value = 'CSR 解析失败：' + (e.message || String(e))
  }
}
// 边粘边等：停止输入 600ms 后再解析，别每个字符都发一次
watch(() => csrForm.csr, () => {
  clearTimeout(csrTimer)
  csrInfo.value = null
  csrErr.value = ''
  csrTimer = setTimeout(inspectCsr, 600)
})
const csrAiValues = computed(() => ({ days: String(csrForm.days) }))
const csrAiContext = computed(() => ({ csr: csrInfo.value, ca: hasCa.value }))
function applyCsrAssist(r) {
  const { applied } = applyAssist(csrForm, r, { ints: ['days'], clamp: { days: [1, 3650] } })
  if (applied) ElMessage.success('已填入有效期，确认身份无误后点「签名」')
}

const filtered = computed(() => {
  const k = q.value.trim().toLowerCase()
  return k ? list.value.filter((c) => String(c.san).toLowerCase().includes(k)) : list.value
})
const { page, per, rows: paged } = usePaged(filtered, { per: 20, reset: [q] })
const agentArgs = computed(() => {
  if (!result.value) return ''
  return '--tls-ca ca.crt --tls-cert ' + result.value.san + '.crt --tls-key ' + result.value.san + '.key'
})

function serial(n) {
  const s = '0x' + Number(n || 0).toString(16).toUpperCase()
  return s.length > 18 ? s.slice(0, 17) + '…' : s
}
function expiry(ms) {
  if (!ms) return '—'
  const d = new Date(ms)
  const days = Math.ceil((ms - Date.now()) / 86400000)
  const p = (x) => String(x).padStart(2, '0')
  return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate()) + ' · ' +
    (days >= 0 ? '剩 ' + days + ' 天' : '已过期')
}
function roleText(r) {
  return { device: '设备', user: '用户', server: '服务端' }[r] || r
}
function certText(s) {
  return { valid: '有效', expiring: '即将到期', expired: '已过期', revoked: '已吊销' }[s] || s
}
function certType(s) {
  return { valid: 'success', expiring: 'warning', expired: 'danger', revoked: 'danger' }[s] || 'info'
}

function addSan() {
  if (manual.sans.length >= 16) return
  manual.sans.push({ type: 'dns', value: '' })
}
function removeSan(i) {
  if (manual.sans.length > 1) manual.sans.splice(i, 1)
}
function onRoleChange(role) {
  if (role === 'server') {
    manual.key_usage = ['digitalSignature', 'keyEncipherment']
    manual.eku = ['serverAuth']
  } else {
    manual.key_usage = ['digitalSignature']
    manual.eku = ['clientAuth']
  }
}

async function load() {
  loading.value = true
  try {
    list.value = await Api.get('/api/v1/certs')
  } catch (e) {
    ElMessage.error('加载失败：' + e.message)
  } finally {
    loading.value = false
  }
}
async function loadDevices() {
  try {
    const arr = await Api.get('/api/v1/agents')
    const rows = Array.isArray(arr) ? arr : (arr.items || [])
    devices.value = rows.slice(0, 500).map((d) => ({ devid: d.devid, name: d.name || '' }))
  } catch (e) {
    devices.value = []
  }
}
async function loadCa() {
  try {
    const r = await Api.get('/api/v1/certs/ca')
    hasCa.value = !!(r && r.cert)
  } catch (e) {
    hasCa.value = false
  }
}

function downloadPem(name, text) {
  if (!text) return
  downloadBlob(new Blob([text], { type: 'application/x-pem-file' }), name)
}
async function downloadCa() {
  try {
    const r = await Api.get('/api/v1/certs/ca')
    downloadPem('ca.crt', r.cert)
  } catch (e) {
    ElMessage.error('下载 CA 失败：' + e.message)
  }
}
function copyArgs() {
  copyText(agentArgs.value, '已复制 agent 参数')
}

async function issue(body) {
  issuing.value = true
  try {
    const r = await Api.post('/api/v1/certs/issue', body)
    result.value = r
    ElMessage.success('已签发 ' + r.san)
    await load()
  } catch (e) {
    ElMessage.error('签发失败：' + e.message)
  } finally {
    issuing.value = false
  }
}

async function doAuto() {
  const ok = await autoRef.value.validate().catch(() => false)
  if (!ok) return
  const devid = auto.devid.trim()
  await issue({
    cn: devid,
    role: 'device',
    days: 90,
    key_type: 'ec',
    curve: 'prime256v1',
    key_usage: ['digitalSignature'],
    ext_key_usage: ['clientAuth'],
    sans: [{ type: 'dns', value: devid }],
  })
}

async function doManual() {
  const ok = await manualRef.value.validate().catch(() => false)
  if (!ok) return
  noteAssistSubmit('certs.manual.issue', manual)
  await issue({
    cn: manual.cn.trim(),
    role: manual.role,
    days: Number(manual.days) || 90,
    key_type: manual.key_type,
    curve: manual.curve,
    key_bits: Number(manual.key_bits),
    key_usage: manual.key_usage,
    ext_key_usage: manual.eku,
    sans: manual.sans
      .filter((s) => s.value && s.value.trim())
      .map((s) => ({ type: s.type, value: s.value.trim() })),
  })
}

async function doSign() {
  const ok = await csrRef.value.validate().catch(() => false)
  if (!ok) return
  signing.value = true
  try {
    noteAssistSubmit('certs.csr.sign', csrForm)
    signed.value = await Api.post('/api/v1/certs/sign', {
      csr: csrForm.csr, days: Number(csrForm.days) || 30,
    })
    ElMessage.success('已签发 ' + signed.value.san)
    await load()
  } catch (e) {
    ElMessage.error('CSR 签名失败：' + e.message)
  } finally {
    signing.value = false
  }
}

async function revoke(row) {
  try {
    await ElMessageBox.confirm('吊销 ' + row.san + '？在线连接会被踢，后续 AUTH 被拒。', '吊销证书',
      { type: 'warning', confirmButtonText: '吊销', cancelButtonText: '取消' })
  } catch (e) { return }
  try {
    await Api.post('/api/v1/certs/revoke', { san: row.san })
    ElMessage.success('已吊销 ' + row.san)
    await load()
  } catch (e) {
    ElMessage.error('吊销失败：' + e.message)
  }
}

onMounted(() => {
  load()
  loadDevices()
  loadCa()
})
</script>

<style scoped>
.gen-tabs :deep(.el-tabs__header) { margin-bottom: 14px; }
.auto-form { display: flex; gap: 12px; align-items: flex-end; flex-wrap: wrap; }
.auto-form :deep(.el-form-item) { margin-bottom: 0; }
.auto-dev { width: min(460px, 70vw); }
.auto-go :deep(.el-form-item__content) { margin-top: 0; }
.auto-hint { margin-top: 10px; }
.manual-form {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 0 18px;
}
.manual-form .span-2 { grid-column: 1 / -1; }
.manual-form :deep(.el-form-item) { margin-bottom: 16px; }
.san-list { width: 100%; display: flex; flex-direction: column; gap: 8px; }
.san-row { display: flex; gap: 8px; align-items: center; }
.san-type { width: 96px; flex: none; }
.san-val { flex: 1; min-width: 0; }
.san-add { align-self: flex-start; }
.csr-item { margin-bottom: 0; }
.csr-item :deep(.el-form-item__content) { width: 100%; }
.csr-foot { display: flex; align-items: center; gap: 10px; margin-top: 10px; }
.csr-hint { font-size: 12px; line-height: 1.6; color: var(--el-text-color-regular); margin-top: 6px; }
.csr-warn { color: var(--el-color-warning); }
.result-grid {
  display: grid;
  grid-template-columns: repeat(4, minmax(0, 1fr));
  gap: 10px 18px;
  margin-bottom: 12px;
}
.result-grid .muted { display: block; font-size: 12px; }
.result-actions { display: flex; gap: 8px; flex-wrap: wrap; }
.agent-args { margin-top: 12px; display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.agent-args code {
  background: var(--el-fill-color-light);
  padding: 4px 8px;
  border-radius: 6px;
  word-break: break-all;
}
.search { width: 220px; }
@media (max-width: 900px) {
  .manual-form { grid-template-columns: 1fr; }
  .manual-form .span-2 { grid-column: auto; }
  .result-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); }
}
@media (max-width: 599px) {
  .auto-dev { width: 100%; }
  .search { width: 100%; }
  .panel-head { flex-wrap: wrap; }
  .csr-foot { flex-wrap: wrap; }
}
</style>

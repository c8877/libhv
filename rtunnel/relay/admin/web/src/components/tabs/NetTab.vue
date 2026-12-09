<template>
  <div class="panel net-panel">
    <div class="tab-bar">
      <span class="muted">{{ ageText || '网络连接与监听' }}</span>
      <span class="spacer" />
      <el-button link type="primary" :loading="loading" @click="onRefresh">刷新</el-button>
    </div>

    <el-alert v-if="err" :title="err" type="warning" :closable="false" show-icon class="net-alert" />
    <div v-else-if="cached && scope !== 'nic'" class="net-cached">
      缓存快照<template v-if="offline"> · 设备离线</template><template v-if="stale"> · 采集超时</template>
      · {{ time(ts) }}
    </div>

    <el-tabs v-model="scope" class="net-tabs" @tab-change="onTabChange">
      <el-tab-pane v-for="t in NET_SCOPES" :key="t.name" :name="t.name">
        <template #label>{{ t.label }} <span v-if="tabCount(t.name)" class="tab-n">{{ tabCount(t.name) }}</span></template>
      </el-tab-pane>
    </el-tabs>

    <div class="net-bar">
      <span class="net-sum">{{ summaryText }}</span>
      <span class="spacer" />
      <el-input v-if="searchable" v-model="q" size="small" clearable class="net-search"
                :placeholder="scope === 'nic' ? '名称 / IP / MAC' : scope === 'unix' ? '路径 / 进程' : scope === 'ipc' ? '键 / 属主 / 进程' : '地址 / 端口 / 进程'" />
      <el-checkbox v-if="scope === 'tcp' || scope === 'udp'" v-model="onlyListen" size="small">
        仅{{ scope === 'tcp' ? '监听' : '未连接' }}
      </el-checkbox>
      <el-radio-group v-if="scope === 'unix'" v-model="unixType" size="small">
        <el-radio-button value="all">全部</el-radio-button>
        <el-radio-button value="STREAM">STREAM</el-radio-button>
        <el-radio-button value="DGRAM">DGRAM</el-radio-button>
      </el-radio-group>
      <el-checkbox v-if="scope !== 'nic'" v-model="withProc" size="small" @change="loadNet(false, true)">进程</el-checkbox>
    </div>

    <!-- 网卡 -->
    <template v-if="scope === 'nic'">
      <el-table v-if="!isPhone" :data="nicRows" size="small" class="net-table">
        <el-table-column label="网卡" min-width="110" prop="name" sortable :sort-orders="TEXT_ORDERS">
          <template #default="{ row }"><span class="mono strong">{{ row.name }}</span></template>
        </el-table-column>
        <el-table-column label="状态" width="118" prop="link"
                         sortable :sort-by="(n) => (nicLinkUp(n) ? 'up' : 'down')"
                         :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <el-tag size="small" :type="nicLinkUp(row) ? 'success' : 'info'">
              {{ row.operstate || (row.up ? 'up' : 'down') }}
            </el-tag>
            <span v-if="row.up === false" class="muted nic-sub">已禁用</span>
          </template>
        </el-table-column>
        <el-table-column label="IP / 掩码" min-width="180" prop="ip" sortable
                         :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <span class="mono">{{ row.ip || '—' }}</span>
            <span v-if="row.netmask" class="muted"> / {{ row.netmask }}</span>
          </template>
        </el-table-column>
        <el-table-column label="MAC" width="152" prop="mac" sortable :sort-orders="TEXT_ORDERS">
          <template #default="{ row }"><span class="mono">{{ row.mac || '—' }}</span></template>
        </el-table-column>
        <el-table-column label="MTU" width="78" align="right" prop="mtu" sortable
                         :sort-orders="NUM_ORDERS">
          <template #default="{ row }">{{ row.mtu || '—' }}</template>
        </el-table-column>
        <el-table-column label="速率" width="90" align="right" prop="speed_mbps" sortable
                         :sort-orders="NUM_ORDERS">
          <template #default="{ row }">{{ row.speed_mbps ? row.speed_mbps + ' M' : '—' }}</template>
        </el-table-column>
        <el-table-column label="收 / 发" min-width="170" prop="rx_bytes"
                         sortable :sort-by="(n) => (n.rx_bytes || 0) + (n.tx_bytes || 0)"
                         :sort-orders="NUM_ORDERS">
          <template #default="{ row }">
            <span class="mono">↓ {{ bytes(row.rx_bytes) }} · ↑ {{ bytes(row.tx_bytes) }}</span>
          </template>
        </el-table-column>
        <el-table-column label="错误" width="88" align="right" prop="errors"
                         sortable :sort-by="(n) => (n.rx_errors || 0) + (n.tx_errors || 0)"
                         :sort-orders="NUM_ORDERS">
          <template #default="{ row }">
            <span class="mono" :class="{ 'nic-err': (row.rx_errors || 0) + (row.tx_errors || 0) > 0 }">
              {{ (row.rx_errors || 0) + (row.tx_errors || 0) }}
            </span>
          </template>
        </el-table-column>
        <template #empty><div class="muted">没有网卡信息</div></template>
      </el-table>
      <div v-else class="net-cards">
        <div v-for="n in nicRows" :key="n.name" class="net-card">
          <div class="nc-top">
            <span class="mono strong">{{ n.name }}</span>
            <el-tag size="small" :type="nicLinkUp(n) ? 'success' : 'info'">{{ n.operstate || (n.up ? 'up' : 'down') }}</el-tag>
            <span class="spacer" />
            <span class="muted">{{ n.speed_mbps ? n.speed_mbps + ' M' : '' }}</span>
          </div>
          <div class="nc-line mono">{{ n.ip || '—' }}<template v-if="n.netmask"> / {{ n.netmask }}</template></div>
          <div class="nc-line mono muted">{{ n.mac || '—' }} · MTU {{ n.mtu || '—' }}</div>
          <div class="nc-line">↓ {{ bytes(n.rx_bytes) }} · ↑ {{ bytes(n.tx_bytes) }}</div>
        </div>
        <div v-if="!nicRows.length" class="muted pad">没有网卡信息</div>
      </div>
    </template>

    <!-- TCP / UDP -->
    <template v-else-if="scope === 'tcp' || scope === 'udp'">
      <el-table :key="scope + '|tcp'" v-if="!isPhone" :data="pageRows" v-loading="loading"
                size="small" class="net-table" @sort-change="onSortChange">
        <el-table-column label="本地地址" min-width="150" prop="local_addr" sortable="custom"
                         :sort-orders="TEXT_ORDERS">
          <template #default="{ row }"><span class="mono">{{ row.local_addr }}</span></template>
        </el-table-column>
        <el-table-column label="本地端口" width="96" align="right" prop="local_port" sortable="custom"
                         :sort-orders="NUM_ORDERS">
          <template #default="{ row }"><span class="mono">{{ row.local_port }}</span></template>
        </el-table-column>
        <el-table-column label="对端地址" min-width="150" prop="remote_addr" sortable="custom"
                         :sort-orders="TEXT_ORDERS">
          <template #default="{ row }"><span class="mono">{{ row.remote_addr }}</span></template>
        </el-table-column>
        <el-table-column label="对端端口" width="96" align="right" prop="remote_port" sortable="custom"
                         :sort-orders="NUM_ORDERS">
          <template #default="{ row }"><span class="mono">{{ row.remote_port || '—' }}</span></template>
        </el-table-column>
        <el-table-column label="状态" width="132" prop="state" sortable="custom" :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <el-tag size="small" :type="stateTone(row.state)">{{ row.state }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column label="进程" min-width="150" prop="pid" sortable="custom" :sort-orders="NUM_ORDERS">
          <template #default="{ row }">{{ procText(row) }}</template>
        </el-table-column>
        <template #empty><div class="muted">没有匹配的连接</div></template>
      </el-table>
      <div v-else class="net-cards" v-loading="loading">
        <div v-for="(r, i) in pageRows" :key="i" class="net-card">
          <div class="nc-top">
            <el-tag size="small" :type="stateTone(r.state)">{{ r.state }}</el-tag>
            <span class="spacer" />
            <span class="mono strong">:{{ r.local_port }}</span>
          </div>
          <div class="nc-line mono">{{ r.local_addr }}</div>
          <div class="nc-line mono">→ {{ r.remote_addr }}<template v-if="r.remote_port">:{{ r.remote_port }}</template></div>
          <div class="nc-line muted">{{ procText(r) }}</div>
        </div>
        <div v-if="!pageRows.length" class="muted pad">没有匹配的连接</div>
      </div>
    </template>

    <!-- UNIX -->
    <template v-else-if="scope === 'unix'">
      <el-table :key="scope + '|unix'" v-if="!isPhone" :data="pageRows" v-loading="loading"
                size="small" class="net-table" @sort-change="onSortChange">
        <el-table-column label="路径" min-width="240" prop="path" sortable="custom" :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <span class="mono">{{ row.path || '— 匿名' }}</span>
            <el-tag v-if="row.abstract" size="small" type="info" class="inline-tag">抽象</el-tag>
          </template>
        </el-table-column>
        <el-table-column label="类型" width="110" prop="type" sortable="custom" :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">{{ row.type }}</template>
        </el-table-column>
        <el-table-column label="状态" width="132" prop="state" sortable="custom" :sort-orders="TEXT_ORDERS">
          <template #default="{ row }">
            <el-tag size="small" :type="stateTone(row.state)">{{ row.state }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column label="inode" width="110" prop="inode" sortable="custom" :sort-orders="NUM_ORDERS">
          <template #default="{ row }"><span class="mono">{{ row.inode }}</span></template>
        </el-table-column>
        <el-table-column label="进程" min-width="150" prop="pid" sortable="custom" :sort-orders="NUM_ORDERS">
          <template #default="{ row }">{{ procText(row) }}</template>
        </el-table-column>
        <template #empty><div class="muted">没有匹配的 UNIX socket</div></template>
      </el-table>
      <div v-else class="net-cards" v-loading="loading">
        <div v-for="(r, i) in pageRows" :key="i" class="net-card">
          <div class="nc-top">
            <el-tag size="small" :type="stateTone(r.state)">{{ r.state }}</el-tag>
            <span class="muted">{{ r.type }}</span>
            <span class="spacer" />
            <span v-if="r.abstract" class="muted">抽象</span>
          </div>
          <div class="nc-line mono">{{ r.path || '— 匿名' }}</div>
          <div class="nc-line muted">{{ procText(r) }}</div>
        </div>
        <div v-if="!pageRows.length" class="muted pad">没有匹配的 UNIX socket</div>
      </div>
    </template>

    <!-- IPC -->
    <template v-else>
      <div class="ipc-tabs">
        <el-radio-group v-model="ipcTab" size="small">
          <el-radio-button value="shm">共享内存 {{ ipcCount('shm') }}</el-radio-button>
          <el-radio-button value="msg">消息队列 {{ ipcCount('msg') }}</el-radio-button>
          <el-radio-button value="sem">信号量 {{ ipcCount('sem') }}</el-radio-button>
          <el-radio-button value="posix">POSIX {{ ipcCount('posix') }}</el-radio-button>
        </el-radio-group>
        <span v-if="ipcTab !== 'posix'" class="muted">{{ ipcLimitText }}</span>
      </div>
      <div v-if="sysvIpcEmpty && ipcTab !== 'posix'" class="muted ipc-hint">
        设备没有 SysV 共享内存/消息队列/信号量（lsipc 为空）；使用 /dev/shm 的 POSIX 对象请在「POSIX」中查看。
      </div>

      <el-table :key="scope + '|' + ipcTab" v-if="!isPhone" :data="pageRows" v-loading="loading"
                size="small" class="net-table" @sort-change="onSortChange">
        <template v-if="ipcTab === 'shm'">
          <el-table-column label="键" width="130" prop="key" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.key }}</span></template></el-table-column>
          <el-table-column label="ID" width="80" prop="id" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }"><span class="mono">{{ row.id }}</span></template></el-table-column>
          <el-table-column label="权限" width="110" prop="perms" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.perms }}</span></template></el-table-column>
          <el-table-column label="大小" width="90" prop="size" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.size }}</template></el-table-column>
          <el-table-column label="附加" width="80" prop="nattch" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.nattch }}</template></el-table-column>
          <el-table-column label="属主" min-width="110" prop="owner" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }">{{ row.owner }}</template></el-table-column>
          <el-table-column label="创建时间" width="100"><template #default="{ row }">{{ row.ctime || '—' }}</template></el-table-column>
          <el-table-column label="创建进程" min-width="140" prop="pid" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ procText(row) }}</template></el-table-column>
        </template>
        <template v-else-if="ipcTab === 'msg'">
          <el-table-column label="键" width="130" prop="key" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.key }}</span></template></el-table-column>
          <el-table-column label="ID" width="80" prop="id" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }"><span class="mono">{{ row.id }}</span></template></el-table-column>
          <el-table-column label="权限" width="110" prop="perms" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.perms }}</span></template></el-table-column>
          <el-table-column label="已用" width="90" prop="used" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.used }}</template></el-table-column>
          <el-table-column label="消息数" width="90" prop="msgs" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.msgs }}</template></el-table-column>
          <el-table-column label="最后发送" width="100" prop="lspid" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.lspid || '—' }}</template></el-table-column>
          <el-table-column label="最后接收" width="100" prop="lrpid" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.lrpid || '—' }}</template></el-table-column>
          <el-table-column label="属主" min-width="110" prop="owner" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }">{{ row.owner }}</template></el-table-column>
        </template>
        <template v-else-if="ipcTab === 'sem'">
          <el-table-column label="键" width="130" prop="key" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.key }}</span></template></el-table-column>
          <el-table-column label="ID" width="80" prop="id" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }"><span class="mono">{{ row.id }}</span></template></el-table-column>
          <el-table-column label="权限" width="110" prop="perms" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.perms }}</span></template></el-table-column>
          <el-table-column label="信号量" width="100" prop="nsems" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.nsems }}</template></el-table-column>
          <el-table-column label="属主" min-width="110" prop="owner" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }">{{ row.owner }}</template></el-table-column>
        </template>
        <template v-else>
          <el-table-column label="名称" min-width="240" prop="name" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.name }}</span></template></el-table-column>
          <el-table-column label="大小" width="100" prop="size" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ row.size }}</template></el-table-column>
          <el-table-column label="权限" width="100" prop="perms" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }"><span class="mono">{{ row.perms }}</span></template></el-table-column>
          <el-table-column label="属主" width="120" prop="owner" sortable="custom" :sort-orders="TEXT_ORDERS"><template #default="{ row }">{{ row.owner }}</template></el-table-column>
          <el-table-column label="修改时间" min-width="160" prop="mtime_ms" sortable="custom" :sort-orders="NUM_ORDERS"><template #default="{ row }">{{ time(row.mtime_ms) }}</template></el-table-column>
        </template>
        <template #empty>
          <div class="muted">没有 {{ ipcTab === 'shm' ? '共享内存段' : ipcTab === 'msg' ? '消息队列' : ipcTab === 'sem' ? '信号量' : '/dev/shm 对象' }}</div>
        </template>
      </el-table>
      <div v-else class="net-cards" v-loading="loading">
        <div v-for="(r, i) in pageRows" :key="i" class="net-card">
          <div class="nc-top">
            <span class="mono strong">{{ ipcTab === 'posix' ? r.name : r.key }}</span>
            <span v-if="ipcTab !== 'posix'" class="muted">#{{ r.id }}</span>
            <span class="spacer" />
            <span class="mono">{{ r.perms }}</span>
          </div>
          <div class="nc-line" v-if="ipcTab === 'shm'">大小 {{ r.size }} · 附加 {{ r.nattch }} · {{ r.owner }}</div>
          <div class="nc-line" v-else-if="ipcTab === 'msg'">已用 {{ r.used }} · {{ r.msgs }} 条 · {{ r.owner }}</div>
          <div class="nc-line" v-else-if="ipcTab === 'sem'">信号量 {{ r.nsems }} · {{ r.owner }}</div>
          <div class="nc-line" v-else>大小 {{ r.size }} · {{ r.owner }} · {{ time(r.mtime_ms) }}</div>
          <div v-if="ipcTab === 'shm'" class="nc-line muted">{{ procText(r) }}</div>
        </div>
        <div v-if="!pageRows.length" class="muted pad">没有数据</div>
      </div>
    </template>

    <div v-if="matched > 5" class="net-pager">
      <el-pagination small background layout="total, sizes, prev, pager, next"
                     :total="matched" :page-sizes="PAGE_SIZES"
                     :page-size="per" v-model:current-page="page"
                     @size-change="onSize" @current-change="onPage" />
    </div>
    <div v-if="truncated" class="muted net-foot">结果已截断，可搜索缩小范围</div>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref, watch } from 'vue'
import { Api } from '@/shared/api.js'
import { NET_SCOPES } from '@/shared/device-nav.js'
import { NUM_ORDERS, TEXT_ORDERS } from '@/shared/tableSort.js'
import { ago, bytes, nicLinkUp, time } from '@/shared/utils.js'

const props = defineProps({
  devid: { type: String, required: true },
  isPhone: { type: Boolean, default: false },
  // 网卡随 sysinfo 一起下发：这里只做过滤、排序和分页，不再单独采集
  nics: { type: Array, default: () => [] },
  sysTs: { type: Number, default: 0 },
  // 只有成为当前页签才拉快照；后台页签保持已有数据，不打请求
  active: { type: Boolean, default: false },
  // 当前子页由 URL 决定；默认网卡不写进 URL
  scope: { type: String, default: '' },
})
const emit = defineEmits(['refresh-sys', 'scope'])

const agentBase = computed(() => '/api/v1/agents/' + encodeURIComponent(props.devid))

const PAGE_SIZES = [5, 10, 20, 50]

const net = ref(null)
const loading = ref(false)
const err = ref('')
const scope = ref(NET_SCOPES.some((t) => t.name === props.scope) ? props.scope : 'nic')
const q = ref('')
const onlyListen = ref(false)
const unixType = ref('all')
const ipcTab = ref('shm')
const withProc = ref(true)
const ts = ref(0)
const cached = ref(false)
const offline = ref(false)
const stale = ref(false)
const page = ref(1)
const per = ref(10)
const sort = reactive({ key: '', dir: 0 })
// tab 上的计数保留最近一次已知值：切到 TCP 后 agent 不再返回 ipc 计数，
// 不能让 IPC 标签变成空。首次进入网络页签时单独拉一次汇总。
const counts = reactive({ tcp: null, udp: null, unix: null, ipc: null })
const ipcCounts = ref({})
let countsLoaded = false
let countsPromise = null
let queryTimer = null
let busy = false

function applyMeta(r) {
  const s = r && r.summary
  if (s) {
    for (const k of ['tcp', 'udp', 'unix', 'ipc']) {
      const n = Number(s[k])
      if (s[k] != null && n >= 0) counts[k] = n
    }
  }
  if (r && r.ipc && r.ipc.counts) ipcCounts.value = r.ipc.counts
}

// scope=ipc 的响应同时带 tcp/udp/unix/ipc 四类总数，一次请求即可把 tab 计数填满
function loadCounts() {
  if (countsLoaded) return Promise.resolve()
  if (countsPromise) return countsPromise
  countsPromise = Api.get(agentBase.value + '/net?scope=ipc&ipc_kind=posix&page=1&page_size=1&proc=0')
    .then((r) => {
      applyMeta(r)
      countsLoaded = true
    })
    .catch(() => {})
    .finally(() => { countsPromise = null })
  return countsPromise
}

function procText(r) {
  if (!r) return '—'
  if (r.comm && r.pid) return r.comm + ' ' + r.pid
  if (r.comm) return r.comm
  if (r.pid) return '#' + r.pid
  return '—'
}

function stateTone(st) {
  if (st === 'LISTEN' || st === 'UNCONN') return 'success'
  if (st === 'ESTABLISHED' || st === 'ESTAB' || st === 'CONNECTED') return 'primary'
  if (st === 'TIME_WAIT' || st === 'CLOSE_WAIT' || st === 'CLOSING') return 'warning'
  return 'info'
}

const nicRows = computed(() => {
  const k = q.value.trim().toLowerCase()
  const list = props.nics
  if (!k) return list
  return list.filter((n) =>
    ((n.name || '') + ' ' + (n.ip || '') + ' ' + (n.mac || '') + ' ' + (n.netmask || ''))
      .toLowerCase().includes(k))
})

const nicUpCount = computed(() => props.nics.filter((n) => nicLinkUp(n)).length)

const rows = computed(() => {
  const n = net.value
  if (scope.value === 'nic') return nicRows.value
  if (!n) return []
  if (scope.value === 'ipc') return (n.ipc && n.ipc[ipcTab.value]) || []
  return ((n[scope.value] || {}).entries) || []
})
// 网卡数据在本地，自己分页；其余由 agent 按 page 返回，这里不再切
const pageRows = computed(() => {
  if (scope.value !== 'nic') return rows.value
  const begin = (page.value - 1) * per.value
  return rows.value.slice(begin, begin + per.value)
})
const matched = computed(() => {
  if (scope.value === 'nic') return nicRows.value.length
  const n = net.value
  if (!n) return 0
  if (scope.value === 'ipc') {
    if (!n.ipc || n.ipc.matched == null) return rows.value.length
    return Number(n.ipc.matched) || 0
  }
  const sec = n[scope.value] || {}
  return sec.matched == null ? rows.value.length : (Number(sec.matched) || 0)
})
// 搜索框按未过滤的条目数决定是否出现，避免输入后结果变少导致搜索框消失
const searchable = computed(() => {
  if (scope.value === 'nic') return props.nics.length > 0
  const n = net.value
  if (!n) return false
  if (scope.value === 'ipc') return (Number(n.ipc && n.ipc.total) || 0) > 8
  return (Number((n[scope.value] || {}).total) || 0) > 8
})
const truncated = computed(() => !!(net.value && net.value[scope.value] && net.value[scope.value].truncated))
const sysvIpcEmpty = computed(() =>
  (Number(ipcCounts.value.shm) || 0) === 0 &&
  (Number(ipcCounts.value.msg) || 0) === 0 &&
  (Number(ipcCounts.value.sem) || 0) === 0)

const summaryText = computed(() => {
  if (scope.value === 'nic') {
    // 手机上时间戳会把单行说明挤成两行，省掉采集时间
    const stamp = !props.isPhone && props.sysTs ? ` · 随系统信息刷新（${time(props.sysTs)}）` : ''
    return `${props.nics.length} 个网卡 · ${nicUpCount.value} 个已连接` + stamp
  }
  const n = net.value
  if (!n) return ''
  if (scope.value === 'ipc') {
    const ipc = n.ipc || {}
    const c = ipc.counts || {
      shm: (ipc.shm || []).length,
      msg: (ipc.msg || []).length,
      sem: (ipc.sem || []).length,
      posix: (ipc.posix || []).length,
    }
    let text = `SysV 共享内存 ${c.shm || 0} · 消息队列 ${c.msg || 0} · 信号量 ${c.sem || 0}` +
      ` · POSIX ${c.posix || 0}` + (ipc.source ? ` · 来源 ${ipc.source}` : '')
    if (matched.value !== (Number(ipc.total) || 0)) text = `匹配 ${matched.value} · ` + text
    return text
  }
  const sec = n[scope.value] || {}
  const total = Number(sec.total) || 0
  const listen = Number(sec.listening) || 0
  const conn = Number(sec.connected) || 0
  const head = matched.value !== total ? `匹配 ${matched.value} / 共 ${total}` : `共 ${total}`
  if (scope.value === 'unix') {
    return `${head} · 监听 ${listen} · 已连接 ${conn} · STREAM ${sec.stream || 0} / DGRAM ${sec.dgram || 0}`
  }
  return `${head} · ${scope.value === 'udp' ? '未连接' : '监听'} ${listen} · 已连接 ${conn}`
})

function tabCount(kind) {
  if (kind === 'nic') return String(props.nics.length)
  const n = counts[kind]
  return n == null ? '' : String(n)
}

function ipcCount(kind) {
  const c = ipcCounts.value || {}
  if (c[kind] != null) return Number(c[kind]) || 0
  const ipc = net.value && net.value.ipc
  return ipc ? (ipc[kind] || []).length : 0
}

const ipcLimitText = computed(() => {
  const ipc = net.value && net.value.ipc
  if (!ipc || !Array.isArray(ipc.limits)) return ''
  if (ipcTab.value === 'posix') return 'POSIX 对象位于 /dev/shm'
  const map = { shm: 'SHMMNI', msg: 'MSGMNI', sem: 'SEMMNI' }
  const it = ipc.limits.find((l) => l.resource === map[ipcTab.value])
  if (!it) return ''
  return `${it.resource} 上限 ${it.limit}` + (it.used && it.used !== '-' ? ` · 已用 ${it.used}` : '')
})

async function loadNet(silent, refresh) {
  // 网卡数据随 sysinfo 一起拉取，不需要单独的采集请求
  if (scope.value === 'nic') {
    err.value = ''
    return
  }
  if (busy && silent) return
  busy = true
  loading.value = true
  if (!silent) err.value = ''
  try {
    const kw = encodeURIComponent(q.value.trim())
    const r = await Api.get(agentBase.value + '/net?scope=' + scope.value +
      '&proc=' + (withProc.value ? '1' : '0') +
      '&page=' + page.value + '&page_size=' + per.value +
      '&q=' + kw + '&listen=' + (onlyListen.value ? '1' : '0') +
      '&utype=' + encodeURIComponent(unixType.value) +
      '&ipc_kind=' + encodeURIComponent(ipcTab.value) +
      '&sort=' + encodeURIComponent(sort.key) + '&dir=' + sort.dir +
      (refresh ? '&refresh=1' : ''))
    net.value = r || null
    applyMeta(r)
    ts.value = Number((r && r.ts) || 0)
    cached.value = !!(r && r.cached)
    offline.value = !!(r && r.offline)
    stale.value = !!(r && r.stale)
    err.value = r && r.error ? (r.error === 'busy' ? '设备正在采集，请稍后重试' : String(r.error)) : ''
    if (page.value > 1 && !pageRows.value.length) page.value = 1
  } catch (e) {
    if (e.status === 404) err.value = '设备离线，暂无网络快照'
    else if (e.status === 504) err.value = '采集超时，请稍后重试'
    else err.value = '网络信息加载失败：' + e.message
  } finally {
    busy = false
    loading.value = false
  }
}

function onPage() { loadNet(false, false) }

function onSize(size) {
  per.value = Number(size) || 10
  page.value = 1
  loadNet(false, false)
}

function onRefresh() {
  // 网卡数据来自 sysinfo，交给父组件重新拉一次全量
  if (scope.value === 'nic') {
    emit('refresh-sys')
    return
  }
  loadNet(false, true)
}

const ageText = computed(() => {
  if (!ts.value) return ''
  const d = Date.now() - ts.value
  return d < 60000 ? '刚刚采集' : ago(ts.value) + ' 前采集'
})

function onSortChange({ prop, order }) {
  sort.key = order ? prop : ''
  sort.dir = order === 'descending' ? -1 : (order === 'ascending' ? 1 : 0)
  page.value = 1
  loadNet(false, false)
}

async function onTabChange() {
  page.value = 1
  sort.key = ''
  sort.dir = 0
  if (scope.value === 'nic') {
    err.value = ''
    return
  }
  // 设备只有 POSIX 共享内存时，直接落到 POSIX 子页，避免先看到空的 SysV 页
  if (scope.value === 'ipc') {
    await loadCounts()
    if (sysvIpcEmpty.value && ipcCount('posix') > 0) ipcTab.value = 'posix'
  }
  loadNet()
}

watch(q, () => {
  page.value = 1
  if (queryTimer) clearTimeout(queryTimer)
  queryTimer = setTimeout(() => loadNet(false, false), 300)
})
watch([onlyListen, unixType, ipcTab], () => {
  page.value = 1
  sort.key = ''
  sort.dir = 0
  loadNet(false, false)
})

// 进入页签才拉数据；reset() 供父组件换设备时清空
function activate() {
  err.value = ''
  loadCounts()
  if (!net.value) onTabChange()
}

// URL 是子页的唯一来源：前进/后退改 ?sub= 时同步内部页签并重新拉数
watch(() => props.scope, (v) => {
  const next = NET_SCOPES.some((t) => t.name === v) ? v : 'nic'
  if (next === scope.value) return
  scope.value = next
  if (props.active) onTabChange()
})

// 点击子页先上报给父组件，由父组件写入 URL；默认的网卡不写
watch(scope, (v) => {
  const want = v === 'nic' ? '' : v
  if (want !== (props.scope || '')) emit('scope', want)
})

watch(() => props.active, (on) => { if (on) activate() })
onMounted(() => { if (props.active) activate() })

// 父组件点「刷新全部」时调用：当前页签是网络才真正拉快照
function refresh(silent) {
  return loadNet(!!silent)
}

defineExpose({ activate, refresh })
</script>

<style scoped>
/* ---- 网络卡片 ---- */
.nic-sub { margin-left: 6px; font-size: 12px; }
.nic-err { color: var(--el-color-danger); }
.ipc-hint { margin: -2px 0 10px; font-size: 12px; }
.net-tabs { margin-bottom: -6px; }
.net-bar {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 10px;
  margin: 6px 0 10px;
}
.net-sum { font-size: 12px; color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.tab-n {
  display: inline-block;
  min-width: 18px;
  margin-left: 4px;
  padding: 0 6px;
  border-radius: 999px;
  background: var(--el-fill-color);
  color: var(--el-text-color-secondary);
  font-size: 11px;
  line-height: 17px;
  text-align: center;
  font-variant-numeric: tabular-nums;
}
.net-tabs :deep(.el-tabs__item.is-active) .tab-n {
  background: var(--el-color-primary-light-9);
  color: var(--el-color-primary);
}
.net-search { width: 220px; }
.net-table { width: 100%; }
.net-table .strong, .net-card .strong { font-weight: 600; }
.inline-tag { margin-left: 6px; }
.ipc-tabs { display: flex; flex-wrap: wrap; align-items: center; gap: 12px; margin: 4px 0 10px; }
.ipc-tabs .muted { font-size: 12px; }
.net-foot { margin-top: 6px; font-size: 12px; }
@media (max-width: 599px) {
  .net-search { width: 100%; }
  .net-bar { gap: 8px; }
  /* 五个 tab 加计数在 390px 下会溢出，收紧内边距和计数徽标 */
  .net-tabs :deep(.el-tabs__item) { padding: 0 7px; }
  .net-tabs .tab-n {
    min-width: 15px;
    margin-left: 2px;
    padding: 0 4px;
    font-size: 10px;
    line-height: 15px;
  }
  .net-tabs :deep(.el-tabs__item:not(.is-active)) .tab-n { display: none; }
}
</style>

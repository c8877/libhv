<template>
  <div class="ft-root">
    <div class="ft-crumb-row">
      <el-breadcrumb separator="/" class="ft-crumbs">
        <el-breadcrumb-item v-for="(c, i) in crumbs" :key="c.path">
          <span v-if="i === crumbs.length - 1" class="mono ft-crumb-cur">{{ c.label }}</span>
          <el-link v-else type="primary" :underline="false" class="mono" @click="loadRoot(c.path)">{{ c.label }}</el-link>
        </el-breadcrumb-item>
      </el-breadcrumb>
      <span class="spacer" />
      <el-input v-model="jumpPath" size="small" clearable class="ft-jump" placeholder="输入绝对路径后回车"
                @keyup.enter="jumpTo">
        <template #append><el-button @click="jumpTo">前往</el-button></template>
      </el-input>
    </div>

    <div v-if="!available" class="plg-hint ft-empty">插件未加载，无法浏览文件</div>
    <template v-else>
      <el-alert v-if="treeErr" type="error" :closable="false" show-icon :title="treeErr" class="ft-alert" />
      <div v-loading="treeLoading" class="ft-tree-wrap" @scroll="closeCtxMenu"
           @contextmenu.prevent.stop="openDirMenu($event)">
        <el-tree ref="treeRef" :data="treeData" node-key="path"
                 :props="{ label: 'name', children: 'children', isLeaf: 'isLeaf' }"
                 lazy :load="loadChildren" show-checkbox check-strictly
                 :expand-on-click-node="false" highlight-current
                 :empty-text="treeLoading ? '读取中…' : '目录为空'"
                 :aria-label="'文件树：' + currentPath"
                 @node-click="onNodeClick"
                 @check="onCheck"
                 @node-expand="onNodeExpand">
          <template #default="{ data }">
            <div class="ft-node" :class="{ 'is-dir': data.is_dir, 'is-link': data.is_link }"
                 @contextmenu.stop.prevent="openNodeMenu($event, data)"
                 @dblclick.stop="openNode(data)">
              <el-icon class="ft-ico"><FolderOpened v-if="data.is_dir" /><Document v-else /></el-icon>
              <span class="ft-name mono" :title="data.path">{{ data.name }}</span>
              <el-tag v-if="data.is_link" size="small" type="warning" effect="plain">链接</el-tag>
              <span class="ft-size">{{ data.is_dir ? '—' : bytes(data.size) }}</span>
              <span class="ft-time">{{ shortTime(data.mtime_ms) }}</span>
            </div>
          </template>
        </el-tree>
      </div>
      <!-- 单个共享右键菜单：用虚拟锚点贴在指针位置，重复右键只替换内容不会叠出多份 -->
      <el-dropdown ref="ctxMenuRef" trigger="contextmenu" virtual-triggering
                   :virtual-ref="ctxVirtualRef" placement="bottom-start" :show-arrow="false"
                   :popper-options="ctxPopperOptions" popper-class="ft-ctx-popper"
                   @command="runNodeCmd">
        <template #dropdown>
          <el-dropdown-menu v-if="ctxMode === 'dir' || ctxData">
            <template v-if="ctxMode === 'node' && ctxData">
              <template v-if="ctxData.is_dir">
                <el-dropdown-item command="open">打开（进入）</el-dropdown-item>
                <el-dropdown-item command="toggle">展开 / 收起</el-dropdown-item>
                <el-dropdown-item divided command="create-file" :disabled="writeBlocked(ops.create)">新建文件</el-dropdown-item>
                <el-dropdown-item command="create-dir" :disabled="writeBlocked(ops.mkdir)">新建目录</el-dropdown-item>
              </template>
              <template v-else>
                <el-dropdown-item command="open">打开（文本）</el-dropdown-item>
                <el-dropdown-item command="open-hex">以 HEX 打开</el-dropdown-item>
                <el-dropdown-item command="open-tail">以尾部打开</el-dropdown-item>
              </template>
              <el-dropdown-item divided command="props">属性</el-dropdown-item>
              <el-dropdown-item command="copy-path">复制路径</el-dropdown-item>
              <el-dropdown-item divided command="move" :disabled="writeBlocked(ops.move)">移动到…</el-dropdown-item>
              <el-dropdown-item command="delete" :disabled="writeBlocked(ops.delete)">
                {{ ctxData.is_dir ? '删除目录（递归）' : '删除文件' }}
              </el-dropdown-item>
            </template>
            <template v-else>
              <el-dropdown-item command="refresh">刷新</el-dropdown-item>
              <el-dropdown-item command="expand-all">全展开</el-dropdown-item>
              <el-dropdown-item command="collapse-all">全收起</el-dropdown-item>
              <el-dropdown-item divided command="create-file" :disabled="writeBlocked(ops.create)">新建文件</el-dropdown-item>
              <el-dropdown-item command="create-dir" :disabled="writeBlocked(ops.mkdir)">新建目录</el-dropdown-item>
              <template v-if="selectedRows.length">
                <el-dropdown-item divided command="move-selected" :disabled="writeBlocked(ops.move)">
                  移动选中项（{{ selectedRows.length }}）…
                </el-dropdown-item>
                <el-dropdown-item command="delete-selected" :disabled="writeBlocked(ops.delete)">
                  删除选中项（{{ selectedRows.length }}）
                </el-dropdown-item>
                <el-dropdown-item command="clear-selection">清空选择</el-dropdown-item>
              </template>
            </template>
          </el-dropdown-menu>
        </template>
      </el-dropdown>
      <div class="plg-hint ft-foot" @contextmenu.prevent.stop="openDirMenu($event)">
        共 {{ treeTotal }} 项<template v-if="treeTruncated">（仅显示前 {{ treeData.length }} 项）</template>
        <template v-if="selectedRows.length"> · 已选 {{ selectedRows.length }} 项</template>
        · 双击目录进入 / 双击文件打开 · 右键节点有完整菜单，右键空白处可刷新/新建/全展开收起
      </div>
      <div v-if="writeBlocked(ops.create) && !isLocal" class="plg-hint ft-foot">需要「管理插件」权限才能新建、删除或移动</div>
    </template>

    <el-alert v-if="notice.text" :type="notice.type" show-icon :closable="true" class="ft-notice"
              :title="notice.text" @close="notice.text = ''" />

    <!-- 新建文件/目录 -->
    <el-dialog v-model="nameDlg.open" :title="nameDlg.kind === 'dir' ? '新建目录' : '新建文件'"
               :width="isPhone ? '92%' : '420px'" append-to-body :close-on-click-modal="false"
               @opened="focusName">
      <el-form label-width="72px" @submit.prevent="submitCreate">
        <el-form-item label="位置">
          <span class="mono ft-dlg-path">{{ nameDlg.base || '/' }}</span>
        </el-form-item>
        <el-form-item label="名称" required>
          <el-input ref="nameInput" v-model.trim="nameDlg.name" clearable
                    :placeholder="nameDlg.kind === 'dir' ? '目录名' : '文件名'"
                    @keyup.enter="submitCreate" />
        </el-form-item>
        <el-alert v-if="nameDlg.err" type="error" :closable="false" show-icon :title="nameDlg.err" />
      </el-form>
      <template #footer>
        <el-button @click="nameDlg.open = false">取消</el-button>
        <el-button type="primary" :loading="nameDlg.loading" @click="submitCreate">
          {{ nameDlg.kind === 'dir' ? '创建目录' : '创建文件' }}
        </el-button>
      </template>
    </el-dialog>

    <!-- 移动到目标目录 -->
    <el-dialog v-model="moveDlg.open" title="移动到" :width="isPhone ? '92%' : '460px'"
               append-to-body :close-on-click-modal="false">
      <el-form label-position="top" @submit.prevent="submitMove">
        <el-form-item label="目标目录（绝对路径，必须已存在）">
          <el-input v-model.trim="moveDlg.dest" clearable placeholder="/绝对路径" @keyup.enter="submitMove" />
        </el-form-item>
        <el-form-item>
          <el-button link size="small" @click="moveDlg.dest = currentPath">填入当前目录</el-button>
        </el-form-item>
        <el-alert v-if="moveDlg.err" type="error" :closable="false" show-icon :title="moveDlg.err" />
        <div class="plg-hint">
          将移动 {{ moveDlg.paths.length }} 项：{{ moveDlg.preview }}
        </div>
      </el-form>
      <template #footer>
        <el-button @click="moveDlg.open = false">取消</el-button>
        <el-button type="primary" :loading="moveDlg.loading" @click="submitMove">移动</el-button>
      </template>
    </el-dialog>

    <!-- 打开文件：文本 / HEX / 尾部 -->
    <el-drawer v-model="viewer.open" :title="'打开 · ' + viewer.name" :size="isPhone ? '100%' : '760px'"
               append-to-body class="ft-viewer-drawer">
      <div class="ft-viewer">
        <div class="ft-viewer-bar">
          <el-segmented v-model="viewer.mode" :options="viewModes" size="small" @change="loadViewer" />
          <span class="spacer" />
          <el-button link type="primary" size="small" :disabled="!viewerText" @click="copyText(viewerText)">复制内容</el-button>
          <el-button link size="small" :loading="viewer.loading" @click="loadViewer">刷新</el-button>
        </div>
        <div class="plg-hint mono ft-viewer-path">{{ viewer.path }}</div>
        <div v-if="viewer.data" class="ft-viewer-meta">
          <el-tag size="small" effect="plain">大小 {{ bytes(viewer.data.size) }}</el-tag>
          <el-tag size="small" effect="plain">已读 {{ bytes(viewer.data.read_bytes) }}</el-tag>
          <el-tag v-if="viewer.data.truncated" size="small" type="warning" effect="plain">
            {{ viewer.mode === 'tail' ? '仅显示文件末尾' : '仅显示开头部分' }}
          </el-tag>
          <el-tag v-if="viewer.data.binary" size="small" type="warning" effect="plain">检测到二进制内容，建议用 HEX 查看</el-tag>
        </div>
        <el-alert v-if="viewer.err" type="error" :closable="false" show-icon :title="viewer.err" />
        <div v-else v-loading="viewer.loading" class="ft-viewer-body">
          <pre v-if="viewerText" class="plg-pre ft-viewer-pre">{{ viewerText }}</pre>
          <el-empty v-else-if="viewer.data" description="空文件" :image-size="42" />
          <el-empty v-else-if="!viewer.loading" description="没有内容" :image-size="42" />
        </div>
      </div>
    </el-drawer>

    <!-- 属性信息卡 -->
    <el-drawer v-model="attr.open" :title="'属性 · ' + (attr.data ? attr.data.name : attr.name)"
               :size="isPhone ? '100%' : '480px'" append-to-body class="ft-attr-drawer">
      <div v-loading="attr.loading" class="ft-attr">
        <el-alert v-if="attr.err" type="error" :closable="false" show-icon :title="attr.err" />
        <template v-else-if="attr.data">
          <div class="ft-attr-head">
            <el-icon class="ft-attr-ico"><FolderOpened v-if="attr.data.is_dir" /><Document v-else /></el-icon>
            <span class="ft-attr-name mono">{{ attr.data.name }}</span>
            <el-tag size="small" effect="plain">{{ typeLabel(attr.data.type) }}</el-tag>
          </div>
          <div class="ft-attr-sec">基本信息</div>
          <el-descriptions :column="1" border size="small" label-width="108px" class="plg-kv">
            <el-descriptions-item label="路径"><span class="mono">{{ attr.data.path }}</span></el-descriptions-item>
            <el-descriptions-item label="类型">
              <el-tag size="small" effect="plain">{{ typeLabel(attr.data.type) }}</el-tag>
            </el-descriptions-item>
            <el-descriptions-item label="大小">
              {{ bytes(attr.data.size) }}<span class="plg-hint">（{{ attr.data.size }} 字节）</span>
            </el-descriptions-item>
            <el-descriptions-item label="占用空间">
              {{ bytes((Number(attr.data.blocks) || 0) * 512) }}
            </el-descriptions-item>
            <el-descriptions-item label="权限">
              <span class="mono">{{ attr.data.mode_str }}（0{{ Number(attr.data.mode).toString(8) }}）</span>
            </el-descriptions-item>
            <el-descriptions-item label="所有者">
              <span class="mono">{{ attr.data.uid }}:{{ attr.data.gid }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="链接数"><span class="mono">{{ attr.data.nlink }}</span></el-descriptions-item>
            <el-descriptions-item label="inode"><span class="mono">{{ attr.data.ino }}</span></el-descriptions-item>
            <el-descriptions-item v-if="attr.data.is_link && attr.data.target" label="链接目标">
              <span class="mono">{{ attr.data.target }}</span>
            </el-descriptions-item>
            <el-descriptions-item v-if="attr.data.real_path && attr.data.real_path !== attr.data.path" label="真实路径">
              <span class="mono">{{ attr.data.real_path }}</span>
            </el-descriptions-item>
          </el-descriptions>
          <div class="ft-attr-sec">时间</div>
          <el-descriptions :column="1" border size="small" label-width="108px" class="plg-kv">
            <el-descriptions-item label="修改时间">{{ time(attr.data.mtime_ms) }}</el-descriptions-item>
            <el-descriptions-item label="访问时间">{{ time(attr.data.atime_ms) }}</el-descriptions-item>
            <el-descriptions-item label="状态变更">{{ time(attr.data.ctime_ms) }}</el-descriptions-item>
          </el-descriptions>
        </template>
        <el-empty v-else-if="!attr.loading" description="没有属性" :image-size="42" />
      </div>
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { bytes, copyText, hexDump, time, timeShort as shortTime } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'

const props = defineProps({
  card: { type: Object, required: true },
  devid: { type: String, default: '' },
  pluginId: { type: String, default: 'sysinfo-storage' },
  isLocal: { type: Boolean, default: false },
  available: { type: Boolean, default: true },
  canWriteCard: { type: Boolean, default: true },
  canOp: { type: Function, default: null },
  callOp: { type: Function, required: true },
  filter: { type: String, default: '' },
})

const { isPhone } = useBreakpoint()

const ops = computed(() => {
  const o = props.card.ops || {}
  return {
    list: o.list || 'file_list',
    stat: o.stat || 'file_stat',
    read: o.read || 'file_read',
    mkdir: o.mkdir || 'file_mkdir',
    create: o.create || 'file_create',
    delete: o.delete || 'file_delete',
    move: o.move || 'file_move',
  }
})
const maxRead = computed(() => Number(props.card.max_read) || 65536)
const viewModes = [
  { label: '文本', value: 'txt' },
  { label: 'HEX', value: 'hex' },
  { label: '尾部', value: 'tail' },
]

const treeRef = ref(null)
const nameInput = ref(null)
const treeData = ref([])
const treeLoading = ref(false)
const treeErr = ref('')
const treeTotal = ref(0)
const treeTruncated = ref(false)
const currentPath = ref('/')
const jumpPath = ref('/')
const expanding = ref(false)
const selectedRows = ref([])
const notice = reactive({ type: 'info', text: '' })

const nameDlg = reactive({ open: false, kind: 'file', base: '/', name: '', loading: false, err: '' })
const moveDlg = reactive({ open: false, paths: [], preview: '', dest: '', loading: false, err: '' })
const viewer = reactive({ open: false, name: '', path: '', mode: 'txt', loading: false, err: '', data: null })
const attr = reactive({ open: false, name: '', loading: false, err: '', data: null })

const ctxMenuRef = ref(null)
const ctxData = ref(null)
const ctxMode = ref('node') // node：节点菜单；dir：空白处/当前目录菜单
const ctxPoint = reactive({ x: 0, y: 0 })
// Element 的 virtual-ref 支持 Measurable（带 getBoundingClientRect 的对象）；
// 方法读取响应式坐标，指针变化时 Popper 会自动重算位置。
const ctxVirtualRef = {
  getBoundingClientRect() {
    return {
      x: ctxPoint.x,
      y: ctxPoint.y,
      width: 0,
      height: 0,
      top: ctxPoint.y,
      bottom: ctxPoint.y,
      left: ctxPoint.x,
      right: ctxPoint.x,
      toJSON() { return { x: ctxPoint.x, y: ctxPoint.y, width: 0, height: 0, top: ctxPoint.y, bottom: ctxPoint.y, left: ctxPoint.x, right: ctxPoint.x } },
    }
  },
}
// 右上/右下贴边时优先翻到上方左对齐，避免菜单盖住指针或横向居中偏移
const ctxPopperOptions = {
  modifiers: [
    { name: 'offset', options: { offset: [0, 0] } },
    { name: 'flip', options: { fallbackPlacements: ['top-start', 'bottom-start'] } },
  ],
}

function closeCtxMenu() {
  if (ctxMenuRef.value) ctxMenuRef.value.handleClose()
}
function onWinMouseDown(e) {
  const t = e.target
  if (t && t.closest) {
    if (t.closest('.ft-ctx-popper')) return
    // 右键另一个节点由节点自己的 contextmenu 直接换内容/位置，不先关闭避免闪烁
    if (e.button === 2 && t.closest('.ft-tree-wrap')) return
  }
  closeCtxMenu()
}
function onWinKeyDown(e) {
  if (e.key === 'Escape') closeCtxMenu()
}

let loadSeq = 0
let viewerSeq = 0
let attrSeq = 0

const crumbs = computed(() => {
  const p = currentPath.value || '/'
  if (p === '/') return [{ label: '/', path: '/' }]
  const out = [{ label: '/', path: '/' }]
  let acc = ''
  for (const part of p.split('/').filter(Boolean)) {
    acc += '/' + part
    out.push({ label: part, path: acc })
  }
  return out
})

const viewerText = computed(() => {
  const d = viewer.data
  if (!d) return ''
  if (d.mode === 'hex') {
    const h = String(d.hex || '')
    const len = Math.floor(h.length / 2)
    const arr = new Uint8Array(len)
    for (let i = 0; i < len; i++) arr[i] = parseInt(h.slice(i * 2, i * 2 + 2), 16)
    return hexDump(arr, Number(d.offset) || 0)
  }
  return String(d.text || '')
})

function normPath(p) {
  let s = String(p || '').trim()
  if (!s || s[0] !== '/') return ''
  if (s.includes('\0')) return ''
  const parts = s.split('/')
  if (parts.some((x) => x === '..')) return ''
  if (s.length > 1) s = s.replace(/\/+$/, '') || '/'
  return s
}
function parentOf(p) {
  if (!p || p === '/') return '/'
  const i = p.lastIndexOf('/')
  return i <= 0 ? '/' : p.slice(0, i)
}
function joinPath(dir, name) {
  return dir === '/' ? '/' + name : dir + '/' + name
}
function typeLabel(t) {
  if (t === 'dir') return '目录'
  if (t === 'file') return '文件'
  if (t === 'link') return '符号链接'
  if (t === 'fifo') return 'FIFO'
  if (t === 'socket') return '套接字'
  if (t === 'char') return '字符设备'
  if (t === 'block') return '块设备'
  return '其他'
}
function mapEntry(e) {
  return Object.assign({}, e, { isLeaf: e.type !== 'dir' })
}
function writeBlocked(op) {
  const name = typeof op === 'string' ? op : 'file_write'
  if (!props.canWriteCard) return true
  if (props.canOp) return !props.canOp(name)
  return false
}
function setNotice(type, text) {
  notice.type = type
  notice.text = text
}

async function fetchDir(path) {
  const r = await props.callOp(ops.value.list, { path })
  if (!r || r.ok !== true) throw new Error((r && r.error) || '读取目录失败')
  return r.data || {}
}

async function loadRoot(path) {
  const target = normPath(path)
  if (!target) {
    ElMessage.warning('请输入绝对路径')
    return
  }
  closeCtxMenu()
  currentPath.value = target
  jumpPath.value = target
  selectedRows.value = []
  treeErr.value = ''
  if (!props.available) {
    treeData.value = []
    treeTotal.value = 0
    return
  }
  const seq = ++loadSeq
  treeLoading.value = true
  try {
    const d = await fetchDir(target)
    if (seq !== loadSeq) return
    treeData.value = (d.entries || []).map(mapEntry)
    treeTotal.value = Number(d.total) || treeData.value.length
    treeTruncated.value = !!d.truncated
    nextTick(() => {
      if (treeRef.value) {
        treeRef.value.setCheckedKeys([])
        treeRef.value.setCurrentKey(null)
      }
    })
  } catch (e) {
    if (seq !== loadSeq) return
    treeData.value = []
    treeTotal.value = 0
    treeTruncated.value = false
    treeErr.value = e.message || String(e)
  } finally {
    if (seq === loadSeq) treeLoading.value = false
  }
}

function loadChildren(node, resolve) {
  const path = node && node.data && node.data.path
  if (!path) { resolve([]); return }
  fetchDir(path).then((d) => {
    resolve((d.entries || []).map(mapEntry))
  }).catch((e) => {
    ElMessage.error('读取 ' + path + ' 失败：' + (e.message || String(e)))
    resolve([])
  })
}

function jumpTo() {
  const p = normPath(jumpPath.value)
  if (!p) {
    ElMessage.warning('请输入以 / 开头的绝对路径')
    jumpPath.value = currentPath.value
    return
  }
  loadRoot(p)
}
function onNodeClick(data) {
  if (!data || !treeRef.value) return
  treeRef.value.setCurrentKey(data.path)
}
function onNodeExpand() { /* 展开由 el-tree 管理，这里保留回调便于后续扩展 */ }
function onCheck(data, info) {
  selectedRows.value = (info && info.checkedNodes) || []
}
function clearSelection() {
  selectedRows.value = []
  if (treeRef.value) treeRef.value.setCheckedKeys([])
}

function showCtxMenu(x, y) {
  ctxPoint.x = x
  ctxPoint.y = y
  nextTick(() => {
    if (ctxMenuRef.value) ctxMenuRef.value.handleOpen()
  })
}
function openNodeMenu(e, data) {
  if (!data) return
  ctxMode.value = 'node'
  ctxData.value = data
  if (treeRef.value) treeRef.value.setCurrentKey(data.path)
  showCtxMenu(e.clientX, e.clientY)
}
function openDirMenu(e) {
  ctxMode.value = 'dir'
  ctxData.value = null
  showCtxMenu(e.clientX, e.clientY)
}

function openNode(data) {
  if (!data) return
  if (data.is_dir) loadRoot(data.path)
  else openFile(data, 'txt')
}
function openFile(data, mode) {
  if (!data) return
  if (data.is_dir) { loadRoot(data.path); return }
  viewer.open = true
  viewer.name = data.name || ''
  viewer.path = data.path || ''
  viewer.mode = mode || 'txt'
  viewer.data = null
  viewer.err = ''
  loadViewer()
}
function loadViewer() {
  if (!viewer.open || !viewer.path) return
  const seq = ++viewerSeq
  viewer.loading = true
  viewer.err = ''
  props.callOp(ops.value.read, {
    path: viewer.path,
    mode: viewer.mode || 'txt',
    max_bytes: maxRead.value,
  }).then((r) => {
    if (seq !== viewerSeq) return
    if (!r || r.ok !== true) {
      viewer.err = (r && r.error) || '打开文件失败'
      viewer.data = null
      return
    }
    viewer.data = r.data || {}
  }).catch((e) => {
    if (seq !== viewerSeq) return
    viewer.err = e.message || String(e)
    viewer.data = null
  }).finally(() => {
    if (seq === viewerSeq) viewer.loading = false
  })
}

function openProps(data) {
  if (!data) return
  attr.open = true
  attr.name = data.name || ''
  attr.data = null
  attr.err = ''
  attr.loading = true
  const seq = ++attrSeq
  props.callOp(ops.value.stat, { path: data.path }).then((r) => {
    if (seq !== attrSeq) return
    if (!r || r.ok !== true) {
      attr.err = (r && r.error) || '读取属性失败'
      return
    }
    attr.data = r.data || {}
  }).catch((e) => {
    if (seq !== attrSeq) return
    attr.err = e.message || String(e)
  }).finally(() => {
    if (seq === attrSeq) attr.loading = false
  })
}

function openCreate(baseDir, kind) {
  if (writeBlocked(kind === 'dir' ? ops.value.mkdir : ops.value.create)) return
  nameDlg.open = true
  nameDlg.kind = kind
  nameDlg.base = baseDir || currentPath.value
  nameDlg.name = ''
  nameDlg.err = ''
  nameDlg.loading = false
}
function focusName() {
  nextTick(() => {
    const el = nameInput.value && nameInput.value.$el
    const input = el && el.querySelector ? el.querySelector('input') : null
    if (input) input.focus()
  })
}
async function submitCreate() {
  if (nameDlg.loading) return
  const name = String(nameDlg.name || '').trim()
  if (!name) { nameDlg.err = '请输入名称'; return }
  if (name === '.' || name === '..' || name.includes('/') || name.includes('\0')) {
    nameDlg.err = '名称不能包含 /，也不能是 . 或 ..'
    return
  }
  if (name.length > 255) { nameDlg.err = '名称过长'; return }
  const base = normPath(nameDlg.base || '/') || '/'
  const path = joinPath(base, name)
  const op = nameDlg.kind === 'dir' ? ops.value.mkdir : ops.value.create
  nameDlg.loading = true
  nameDlg.err = ''
  try {
    const r = await props.callOp(op, { path })
    if (!r || r.ok !== true) {
      nameDlg.err = (r && r.error) || (nameDlg.kind === 'dir' ? '创建目录失败' : '创建文件失败')
      return
    }
    nameDlg.open = false
    setNotice('success', (nameDlg.kind === 'dir' ? '已创建目录 ' : '已创建文件 ') + path)
    ElMessage.success(nameDlg.kind === 'dir' ? '目录已创建' : '文件已创建')
    await refreshDirs([base])
  } catch (e) {
    nameDlg.err = e.message || String(e)
  } finally {
    nameDlg.loading = false
  }
}

function topRows(rows) {
  const list = (rows || []).filter((r) => r && r.path).slice().sort((a, b) => a.path.length - b.path.length)
  const out = []
  for (const row of list) {
    const covered = out.some((top) => row.path.length > top.path.length && row.path.startsWith(top.path) &&
      (top.path === '/' || row.path[top.path.length] === '/'))
    if (!covered && !out.some((top) => top.path === row.path)) out.push(row)
  }
  return out
}
function targetsFor(data) {
  if (!data) return []
  const sel = selectedRows.value
  if (sel.some((r) => r.path === data.path)) return sel
  return [data]
}

async function deleteTargets(rows) {
  if (writeBlocked(ops.value.delete)) return
  const targets = topRows(rows)
  if (!targets.length) return
  const dirs = targets.filter((r) => r.is_dir).length
  const names = targets.slice(0, 4).map((r) => r.name || r.path).join('、') + (targets.length > 4 ? ' 等' : '')
  const msg = '将删除 ' + targets.length + ' 个项目（' + names + '）' +
    (dirs ? '，其中 ' + dirs + ' 个目录会连同全部子项递归删除' : '') + '，删除后无法恢复。'
  try {
    await ElMessageBox.confirm(msg, '删除确认', {
      type: 'warning',
      confirmButtonText: '删除',
      cancelButtonText: '取消',
      confirmButtonClass: 'el-button--danger',
    })
  } catch (e) {
    return
  }
  const paths = targets.map((r) => r.path)
  try {
    const r = await props.callOp(ops.value.delete, { paths })
    if (!r || r.ok !== true) {
      setNotice('error', (r && r.error) || '删除失败')
      ElMessage.error((r && r.error) || '删除失败')
      return
    }
    const d = r.data || {}
    const deleted = d.deleted || []
    const failed = d.failed || []
    if (failed.length) {
      const first = failed[0]
      setNotice('error', '删除完成 ' + deleted.length + ' 项，失败 ' + failed.length + ' 项：' +
        (first.path + '（' + first.error + '）'))
    } else {
      setNotice('success', '已删除 ' + deleted.length + ' 项')
      ElMessage.success('已删除')
    }
    clearSelection()
    await refreshDirs(paths.map(parentOf))
  } catch (e) {
    setNotice('error', e.message || String(e))
    ElMessage.error(e.message || String(e))
  }
}

function openMove(rows) {
  if (writeBlocked(ops.value.move)) return
  const targets = topRows(rows)
  if (!targets.length) return
  moveDlg.open = true
  moveDlg.paths = targets.map((r) => r.path)
  moveDlg.preview = targets.slice(0, 4).map((r) => r.name || r.path).join('、') +
    (targets.length > 4 ? ' 等 ' + targets.length + ' 项' : '')
  moveDlg.dest = currentPath.value
  moveDlg.err = ''
  moveDlg.loading = false
}
async function submitMove() {
  if (moveDlg.loading) return
  const dest = normPath(moveDlg.dest)
  if (!dest) { moveDlg.err = '目标目录必须是以 / 开头的绝对路径'; return }
  moveDlg.loading = true
  moveDlg.err = ''
  try {
    const r = await props.callOp(ops.value.move, { paths: moveDlg.paths, dest })
    if (!r || r.ok !== true) {
      moveDlg.err = (r && r.error) || '移动失败'
      return
    }
    const d = r.data || {}
    const moved = d.moved || []
    const failed = d.failed || []
    const okCount = moved.length
    const movedPaths = moved.map((x) => x.from).filter(Boolean)
    if (failed.length) {
      const first = failed[0]
      moveDlg.err = '成功 ' + okCount + ' 项，失败 ' + failed.length + ' 项：' +
        (first.path + '（' + first.error + '）')
      if (okCount > 0) {
        clearSelection()
        await refreshDirs([...movedPaths.map(parentOf), dest])
      }
      return
    }
    moveDlg.open = false
    setNotice('success', '已移动 ' + okCount + ' 项到 ' + dest)
    ElMessage.success('已移动')
    clearSelection()
    await refreshDirs([...movedPaths.map(parentOf), dest])
  } catch (e) {
    moveDlg.err = e.message || String(e)
  } finally {
    moveDlg.loading = false
  }
}

async function refreshDirs(dirs) {
  const list = Array.from(new Set((dirs || []).filter(Boolean)))
  if (!list.length) return
  if (list.includes(currentPath.value)) {
    await loadRoot(currentPath.value)
    return
  }
  for (const dir of list) {
    const node = treeRef.value && treeRef.value.getNode ? treeRef.value.getNode(dir) : null
    if (!node || !node.loaded) continue
    try {
      const d = await fetchDir(dir)
      if (treeRef.value && treeRef.value.updateKeyChildren) {
        treeRef.value.updateKeyChildren(dir, (d.entries || []).map(mapEntry))
      }
    } catch (e) {
      // 子目录内容刷新失败时保留原列表，下次展开/刷新会重取
    }
  }
}

function toggleExpand(data) {
  if (!data || !data.is_dir || !treeRef.value) return
  const node = treeRef.value.getNode(data.path)
  if (!node) return
  if (node.expanded) node.collapse()
  else node.expand()
}

async function expandAll() {
  if (expanding.value || !treeRef.value) return
  const MAX_DIRS = 200
  const MAX_NODES = 3000
  expanding.value = true
  let dirs = 0
  let nodes = 0
  let truncated = false
  try {
    const walk = (node) => new Promise((resolve) => {
      if (!node || node.isLeaf || dirs >= MAX_DIRS || nodes >= MAX_NODES) {
        truncated = true
        resolve()
        return
      }
      node.expand(async () => {
        await nextTick()
        dirs++
        const children = node.childNodes || []
        nodes += children.length
        if (nodes >= MAX_NODES) { truncated = true; resolve(); return }
        for (const ch of children) {
          if (ch.isLeaf) continue
          if (dirs >= MAX_DIRS) { truncated = true; break }
          await walk(ch)
        }
        resolve()
      })
    })
    for (const data of treeData.value) {
      if (dirs >= MAX_DIRS || nodes >= MAX_NODES) { truncated = true; break }
      const node = treeRef.value.getNode(data.path)
      if (node && !node.isLeaf) await walk(node)
    }
    if (truncated) ElMessage.warning('目录较多，仅展开前 ' + MAX_DIRS + ' 个目录')
  } finally {
    expanding.value = false
  }
}

function collapseAll() {
  if (!treeRef.value) return
  const map = (treeRef.value.store && treeRef.value.store.nodesMap) || {}
  for (const key of Object.keys(map)) {
    const node = map[key]
    if (node && node.expanded) node.collapse()
  }
}

function runNodeCmd(cmd) {
  if (cmd === 'refresh') { loadRoot(currentPath.value); return }
  if (cmd === 'expand-all') { expandAll(); return }
  if (cmd === 'collapse-all') { collapseAll(); return }
  if (cmd === 'clear-selection') { clearSelection(); return }
  if (cmd === 'delete-selected') { deleteTargets(selectedRows.value); return }
  if (cmd === 'move-selected') { openMove(selectedRows.value); return }
  if (cmd === 'create-file' || cmd === 'create-dir') {
    const kind = cmd === 'create-file' ? 'file' : 'dir'
    const data = ctxData.value
    const base = (ctxMode.value === 'node' && data)
      ? (data.is_dir ? data.path : parentOf(data.path))
      : currentPath.value
    openCreate(base, kind)
    return
  }
  const data = ctxData.value
  if (!data) return
  if (cmd === 'open') openNode(data)
  else if (cmd === 'open-hex') openFile(data, 'hex')
  else if (cmd === 'open-tail') openFile(data, 'tail')
  else if (cmd === 'props') openProps(data)
  else if (cmd === 'toggle') toggleExpand(data)
  else if (cmd === 'copy-path') copyText(data.path, '路径已复制')
  else if (cmd === 'delete') deleteTargets(targetsFor(data))
  else if (cmd === 'move') openMove(targetsFor(data))
}

function initRoot() {
  const p = normPath(props.filter || props.card.root || '/') || '/'
  loadRoot(p)
}
watch(() => props.available, (on) => {
  if (on) initRoot()
  else { treeData.value = []; treeErr.value = '' }
})
watch(() => props.filter, (f) => {
  const p = normPath(f)
  if (p && p !== currentPath.value) loadRoot(p)
})
watch(() => props.devid, () => {
  clearSelection()
  initRoot()
})
onMounted(() => {
  window.addEventListener('mousedown', onWinMouseDown, true)
  window.addEventListener('keydown', onWinKeyDown, true)
})
onBeforeUnmount(() => {
  window.removeEventListener('mousedown', onWinMouseDown, true)
  window.removeEventListener('keydown', onWinKeyDown, true)
  closeCtxMenu()
})
initRoot()
</script>

<style scoped>
.ft-root { min-width: 0; }
.spacer { flex: 1; }
.ft-crumb-row { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; min-width: 0; }
.ft-crumbs { min-width: 0; flex: 1 1 auto; overflow: hidden; white-space: nowrap; }
.ft-crumbs :deep(.el-breadcrumb__inner) { font-size: 12px; }
.ft-crumb-cur { font-size: 12px; color: var(--el-text-color-regular); }
.ft-jump { width: 260px; max-width: 46%; }
.ft-empty { padding: 24px 0; text-align: center; }
.ft-alert { margin-bottom: 8px; }
.ft-tree-wrap {
  min-height: 160px;
  max-height: 520px;
  overflow: auto;
  padding: 6px 4px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 6px;
  background: var(--el-fill-color-blank);
}
.ft-tree-wrap :deep(.el-tree) { background: transparent; color: var(--el-text-color-regular); }
.ft-tree-wrap :deep(.el-tree-node__content) { height: 30px; border-radius: 4px; }
.ft-tree-wrap :deep(.el-tree-node__content:hover) { background: var(--el-fill-color-light); }
.ft-tree-wrap :deep(.el-tree-node.is-current > .el-tree-node__content) { background: var(--el-color-primary-light-9); }
.ft-node {
  display: flex;
  align-items: center;
  gap: 6px;
  min-width: 0;
  width: 100%;
  height: 28px;
  font-size: 12.5px;
  cursor: default;
  padding-right: 8px;
  box-sizing: border-box;
}
.ft-ico { flex: none; color: var(--el-color-info); }
.ft-node.is-dir .ft-ico { color: var(--el-color-warning); }
.ft-node.is-link .ft-ico { color: var(--el-color-primary); }
.ft-name { flex: 1 1 auto; min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.ft-node.is-dir .ft-name { font-weight: 600; }
.ft-size { flex: none; width: 86px; text-align: right; color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums; }
.ft-time { flex: none; width: 136px; text-align: right; color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums; }
.ft-foot { margin-top: 6px; }
.ft-notice { margin-top: 10px; }
.ft-dlg-path { word-break: break-all; font-size: 12px; }
.ft-viewer { display: flex; flex-direction: column; gap: 8px; min-height: 0; }
.ft-viewer-bar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.ft-viewer-path { word-break: break-all; }
.ft-viewer-meta { display: flex; gap: 6px; flex-wrap: wrap; }
.ft-viewer-body { min-height: 220px; }
.ft-viewer-pre { max-height: calc(100vh - 260px); overflow: auto; }
.ft-attr-head { display: flex; align-items: center; gap: 8px; margin: 2px 0 12px; min-width: 0; }
.ft-attr-ico { font-size: 24px; color: var(--el-color-warning); flex: none; }
.ft-attr-name { font-size: 16px; font-weight: 600; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.ft-attr-sec { margin: 14px 0 6px; font-size: 12px; font-weight: 600; color: var(--el-text-color-secondary); }
.ft-attr-sec:first-of-type { margin-top: 0; }
@media (max-width: 760px) {
  .ft-crumb-row { flex-wrap: wrap; }
  .ft-crumb-row .ft-crumbs { flex-basis: 100%; order: 3; }
  .ft-jump { max-width: none; flex: 1 1 200px; width: auto; }
  .ft-size { width: 72px; }
  .ft-time { width: 92px; font-size: 11px; }
  .ft-tree-wrap { max-height: 420px; }
}
</style>

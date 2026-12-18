<template>
  <div class="ft-root">
    <div class="ft-crumb-row">
      <el-breadcrumb v-if="crumbs.length" separator="/" class="ft-crumbs">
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

      <!-- 勾选后的批量操作条：平时不占位，选中才出现 -->
      <div v-if="selectedRows.length" class="ft-selbar">
        <el-tag size="small" type="info" effect="plain">已选 {{ selectedRows.length }} 项</el-tag>
        <el-button size="small" :loading="batchUsageLoading" :disabled="!selectedDirRows.length"
                   @click="usageSelected">
          统计占用{{ selectedDirRows.length ? ' (' + selectedDirRows.length + ')' : '' }}
        </el-button>
        <el-button size="small" :disabled="writeBlocked(ops.move)" @click="openMove(selectedRows)">移动到…</el-button>
        <el-button size="small" type="danger" plain :disabled="writeBlocked(ops.delete)"
                   @click="deleteTargets(selectedRows)">删除</el-button>
        <el-button link size="small" @click="clearSelection">清空选择</el-button>
      </div>

      <div v-loading="treeLoading" class="ft-tree-wrap" @scroll="closeCtxMenu"
           @click.capture="onTableClickCapture"
           @contextmenu.prevent.stop="openDirMenu($event)">
        <el-table ref="tableRef" :data="pagedTreeData" row-key="path"
                  :tree-props="{ children: 'children', hasChildren: 'hasChildren', checkStrictly: true }"
                  lazy :load="loadChildren"
                  size="small" stripe highlight-current-row
                  class="ft-table"
                  :default-sort="{ prop: 'size', order: 'descending' }"
                  :aria-label="'文件列表：' + currentPath"
                  @sort-change="onSortChange"
                  @selection-change="onSelectionChange"
                  @row-dblclick="onRowDblclick"
                  @row-contextmenu="onRowContextMenu">
          <el-table-column type="selection" width="40" reserve-selection />
          <el-table-column prop="name" label="名称" min-width="180" sortable="custom" class-name="ft-name-col">
            <template #default="{ row }">
              <span class="ft-node" :class="{ 'is-dir': row.is_dir, 'is-link': row.is_link }">
                <el-icon class="ft-ico"><FolderOpened v-if="row.is_dir" /><Document v-else /></el-icon>
                <span class="ft-name mono" :title="row.path">{{ row.name }}</span>
                <el-tag v-if="row.is_link" size="small" type="warning" effect="plain">链接</el-tag>
                <span v-if="isPhone" class="ft-inline-size">
                  <el-button v-if="row.is_dir && !row.usage_done" link type="primary" size="small"
                             :loading="row.usage_pending" @click.stop="requestUsage(row)">
                    {{ row.usage_pending ? '' : '统计' }}
                  </el-button>
                  <template v-else>{{ row.is_dir ? dirUsageText(row) : bytes(row.size) }}</template>
                </span>
              </span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="type" label="类型" width="88" sortable="custom">
            <template #default="{ row }">{{ typeLabel(row.type) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="size" label="大小" width="96" align="right" sortable="custom"
                            :sort-orders="['descending', 'ascending']">
            <template #default="{ row }">
              <template v-if="row.is_dir">
                <el-button v-if="!row.usage_done" link type="primary" size="small" :loading="row.usage_pending"
                           @click.stop="requestUsage(row)">
                  {{ row.usage_pending ? '' : '统计' }}
                </el-button>
                <el-tooltip v-else :content="dirUsageTip(row)" placement="top">
                  <span class="ft-size">{{ dirUsageText(row) }}</span>
                </el-tooltip>
              </template>
              <span v-else class="ft-size">{{ bytes(row.size) }}</span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="mtime_ms" label="修改时间" width="156" sortable="custom">
            <template #default="{ row }">
              <span class="ft-time">{{ shortTime(row.mtime_ms) }}</span>
            </template>
          </el-table-column>
          <el-table-column label="操作" :width="isPhone ? 64 : 150">
            <template #default="{ row }">
              <div class="ft-ops" @click.stop>
                <el-space :size="4">
                  <template v-if="!isPhone">
                    <el-button link type="primary" size="small" @click="openNode(row)">打开</el-button>
                    <el-button link size="small" @click="openProps(row)">属性</el-button>
                  </template>
                  <el-dropdown trigger="click" @command="(cmd) => runRowCmd(row, cmd)">
                    <el-button link type="primary" size="small">{{ isPhone ? '操作' : '更多' }}</el-button>
                    <template #dropdown>
                      <el-dropdown-menu>
                        <template v-if="row.is_dir">
                          <el-dropdown-item command="open">打开（进入）</el-dropdown-item>
                          <el-dropdown-item command="toggle">展开 / 收起</el-dropdown-item>
                          <el-dropdown-item command="usage">统计空间占用</el-dropdown-item>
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
                          {{ row.is_dir ? '删除目录（递归）' : '删除文件' }}
                        </el-dropdown-item>
                      </el-dropdown-menu>
                    </template>
                  </el-dropdown>
                </el-space>
              </div>
            </template>
          </el-table-column>
          <template #empty>
            <el-empty :description="treeLoading ? '读取中…' : '目录为空'" :image-size="42" />
          </template>
        </el-table>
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
                <el-dropdown-item command="usage">统计空间占用</el-dropdown-item>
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
              <el-dropdown-item command="go-up" :disabled="currentPath === '/'">上一级</el-dropdown-item>
              <el-dropdown-item command="expand-all">全展开</el-dropdown-item>
              <el-dropdown-item command="collapse-all">全收起</el-dropdown-item>
              <el-dropdown-item divided command="create-file" :disabled="writeBlocked(ops.create)">新建文件</el-dropdown-item>
              <el-dropdown-item command="create-dir" :disabled="writeBlocked(ops.mkdir)">新建目录</el-dropdown-item>
              <template v-if="selectedRows.length">
                <el-dropdown-item v-if="selectedDirRows.length" divided command="usage-selected">
                  统计选中项空间占用（{{ selectedDirRows.length }} 个目录）
                </el-dropdown-item>
                <el-dropdown-item :divided="!selectedDirRows.length" command="move-selected" :disabled="writeBlocked(ops.move)">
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
      <div v-if="treeData.length > PAGE_SIZE" class="ft-pager">
        <el-pagination :layout="isPhone ? 'prev, pager, next' : 'total, prev, pager, next'"
                       :pager-count="isPhone ? 3 : 7" :small="isPhone"
                       :total="treeData.length" :page-size="PAGE_SIZE" :current-page="treePage"
                       @current-change="(p) => { treePage = p }" />
      </div>
      <div class="plg-hint ft-foot" @contextmenu.prevent.stop="openDirMenu($event)">
        共 {{ treeTotal }} 项<template v-if="treeTruncated">（仅显示前 {{ treeData.length }} 项）</template>
        <template v-if="selectedRows.length"> · 已选 {{ selectedRows.length }} 项</template>
        · 双击目录进入 / 双击文件打开 · 表头可排序 · 右键节点有完整菜单，右键空白处可刷新/上一级/新建/全展开收起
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
            <template v-if="attr.data.is_dir">
              <el-descriptions-item label="目录空间占用">
                <span v-if="attr.usageLoading" class="muted">统计中…</span>
                <template v-else-if="attr.usage">
                  <span>{{ bytes(attr.usage.disk_bytes) }}</span>
                  <span v-if="attr.usage.truncated" class="plg-hint">（采样上限，仅部分）</span>
                </template>
                <span v-else class="muted">未统计</span>
                <el-button link type="primary" size="small" :loading="attr.usageLoading" @click="loadAttrUsage">
                  {{ attr.usage ? '重新统计' : '开始统计' }}
                </el-button>
              </el-descriptions-item>
              <el-descriptions-item v-if="attr.usage" label="包含内容">
                文件 {{ attr.usage.files }} 个 · 目录 {{ attr.usage.dirs }} 个 · 表观大小 {{ bytes(attr.usage.apparent_bytes) }}
              </el-descriptions-item>
            </template>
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
    usage: o.usage || 'file_usage',
  }
})
const maxRead = computed(() => Number(props.card.max_read) || 65536)
const viewModes = [
  { label: '文本', value: 'txt' },
  { label: 'HEX', value: 'hex' },
  { label: '尾部', value: 'tail' },
]

const PAGE_SIZE = 10
const tableRef = ref(null)
const nameInput = ref(null)
const treeData = ref([])
const treePage = ref(1)
const pagedTreeData = computed(() => treeData.value.slice((treePage.value - 1) * PAGE_SIZE, treePage.value * PAGE_SIZE))
const treeLoading = ref(false)
const treeErr = ref('')
const treeTotal = ref(0)
const treeTruncated = ref(false)
const currentPath = ref('/')
const jumpPath = ref('/')
const expanding = ref(false)
const selectedRows = ref([])
const selectedDirRows = computed(() => selectedRows.value.filter((r) => r && r.is_dir))
const batchUsageLoading = ref(false)
const notice = reactive({ type: 'info', text: '' })
// 文件树默认按占用空间从大到小排：目录已统计的按占用排（未统计排后），
// 目录始终在文件之前；点表头可切换其它列或反序。
const sortState = reactive({ prop: 'size', order: 'descending' })

// 已加载过的子目录内容（path -> entries），用于排序变化/刷新时回写 el-table 的懒加载节点
const dirChildren = new Map()
const dirPromises = new Map()

const nameDlg = reactive({ open: false, kind: 'file', base: '/', name: '', loading: false, err: '' })
const moveDlg = reactive({ open: false, paths: [], preview: '', dest: '', loading: false, err: '' })
const viewer = reactive({ open: false, name: '', path: '', mode: 'txt', loading: false, err: '', data: null })
const attr = reactive({ open: false, name: '', path: '', loading: false, err: '', data: null, usage: null, usageLoading: false })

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

// 面包屑从根目录「/」开始：/opt/data 显示 / / opt / data，父级可点击返回
const crumbs = computed(() => {
  const p = currentPath.value || '/'
  const out = [{ label: '/', path: '/' }]
  if (p === '/') return out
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
function rowSizeValue(r) {
  if (r.is_dir) return r.usage_done ? (Number(r.usage_bytes) || 0) : -1
  return Number(r.size) || 0
}
function dirUsageText(r) {
  if (r.usage_pending) return '统计中…'
  if (!r.usage_done) return '统计'
  return (r.usage_partial ? '≥ ' : '') + bytes(r.usage_bytes)
}
function dirUsageTip(r) {
  if (r.usage_pending) return '正在递归统计目录空间占用'
  if (r.usage_bytes === undefined || r.usage_bytes === null) return '尚无空间占用数据'
  const f = Number(r.usage_files) || 0
  const d = Number(r.usage_dirs) || 0
  return '空间占用（du 口径）：' + bytes(r.usage_bytes) + '，文件 ' + f + ' 个、目录 ' + d + ' 个' +
    (r.usage_partial ? '（已达采样上限，结果为部分统计）' : '')
}
function mapEntry(e) {
  // el-table 懒加载树按 hasChildren 判断是否画展开箭头
  const row = Object.assign({}, e, { hasChildren: !!e.is_dir, isLeaf: e.type !== 'dir' })
  if (row.is_dir) {
    row.usage_pending = false
    row.usage_done = false
  }
  return row
}

function applyUsageToRow(row, it) {
  row.usage_pending = false
  if (it && it.ok) {
    row.usage_done = true
    row.usage_bytes = Number(it.disk_bytes) || 0
    row.usage_apparent = Number(it.apparent_bytes) || 0
    row.usage_files = Number(it.files) || 0
    row.usage_dirs = Number(it.dirs) || 0
    row.usage_partial = !!it.truncated
  }
  else {
    row.usage_done = false
    row.usage_bytes = null
    row.usage_partial = false
  }
}
function rowPathFromTr(tr) {
  const el = tr && tr.querySelector && tr.querySelector('.ft-name')
  return el ? (el.getAttribute('title') || '') : ''
}
let lastSelPath = ''
function isRowSelected(row) {
  if (!row) return false
  return selectedRows.value.some((r) => r && r.path === row.path)
}
// 已加载的下级行（已展开或曾展开过的目录）；未加载的层级在展开时由 loadChildren 补选
function descendantRows(row, out = []) {
  if (!row || !row.is_dir) return out
  const children = dirChildren.get(row.path) || []
  for (const ch of children) {
    if (!ch) continue
    out.push(ch)
    if (ch.is_dir) descendantRows(ch, out)
  }
  return out
}
function ancestorDirRows(row) {
  const out = []
  let p = parentOf(row && row.path)
  while (p && p !== '/') {
    const r = findRow(p)
    if (r && r.is_dir) out.push(r)
    p = parentOf(p)
  }
  return out
}
// 选中/取消目录时连带全选/全不选所有下级；取消下级时把祖先目录也取消，避免目录显示选中但子项未选
function setRowChecked(row, checked, cascade = true) {
  if (!row || !tableRef.value) return
  tableRef.value.toggleRowSelection(row, checked)
  if (!cascade) return
  if (checked) {
    if (!row.is_dir) return
    for (const ch of descendantRows(row)) tableRef.value.toggleRowSelection(ch, true)
  }
  else {
    for (const ch of ancestorDirRows(row)) tableRef.value.toggleRowSelection(ch, false)
    if (row.is_dir) {
      for (const ch of descendantRows(row)) tableRef.value.toggleRowSelection(ch, false)
    }
  }
}

// 行首复选框点击统一接管：Shift 范围多选 + 目录级联选择
function onTableClickCapture(e) {
  const t = e.target
  if (!t || !t.closest) return
  const tr = t.closest('tr.el-table__row')
  if (!tr) return
  const td = t.closest('td')
  if (!td || td !== tr.querySelector('td')) return
  if (!t.closest('.el-checkbox')) return
  const path = rowPathFromTr(tr)
  if (!path) return
  const row = findRow(path)
  if (!row) return
  const tbody = tr.closest('tbody')
  const trs = tbody ? Array.from(tbody.querySelectorAll('tr.el-table__row')) : [tr]
  const curIdx = trs.indexOf(tr)

  // Shift 范围多选：选中锚点到当前行之间的可见行，并级联选中其中的目录下级
  if (e.shiftKey) {
    const anchorIdx = trs.findIndex((x) => rowPathFromTr(x) === lastSelPath)
    if (curIdx < 0 || anchorIdx < 0) {
      lastSelPath = path
      return
    }
    e.preventDefault()
    e.stopPropagation()
    if (typeof e.stopImmediatePropagation === 'function') e.stopImmediatePropagation()
    const lo = Math.min(anchorIdx, curIdx)
    const hi = Math.max(anchorIdx, curIdx)
    if (!tableRef.value) return
    tableRef.value.clearSelection()
    for (let i = lo; i <= hi; i++) {
      const r = findRow(rowPathFromTr(trs[i]))
      if (r) setRowChecked(r, true)
    }
    return
  }

  // 普通点击：自己切换选中状态并级联下级/祖先，不再交给 Element 默认切换
  e.preventDefault()
  e.stopPropagation()
  if (typeof e.stopImmediatePropagation === 'function') e.stopImmediatePropagation()
  lastSelPath = path
  setRowChecked(row, !isRowSelected(row))
}

async function usageSelected() {
  const dirs = selectedDirRows.value
  if (!dirs.length || batchUsageLoading.value) return
  batchUsageLoading.value = true
  for (const r of dirs) {
    r.usage_pending = true
    r.usage_done = false
  }
  try {
    const r = await props.callOp(ops.value.usage, { paths: dirs.map((x) => x.path), refresh: true })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '空间占用统计失败')
    const byPath = new Map()
    for (const it of (r.data && r.data.items) || []) if (it && it.path) byPath.set(it.path, it)
    let okCount = 0
    for (const row of dirs) {
      const it = byPath.get(row.path)
      applyUsageToRow(row, it)
      if (it && it.ok) okCount++
    }
    if (sortState.prop === 'size' && sortState.order) applySort(false)
    if (okCount < dirs.length) {
      ElMessage.warning('已统计 ' + okCount + ' 个目录，' + (dirs.length - okCount) + ' 个失败')
    }
    else {
      ElMessage.success('已统计 ' + okCount + ' 个目录的空间占用')
    }
  }
  catch (e) {
    for (const row of dirs) {
      row.usage_pending = false
      row.usage_done = false
    }
    ElMessage.error(e.message || String(e))
  }
  finally {
    batchUsageLoading.value = false
  }
}

// 按需统计：只有点大小列「统计」、右键菜单或属性卡的「开始统计」时才递归扫描该目录
function requestUsage(row, refresh = false) {
  if (!row || !row.is_dir || row.usage_pending || typeof props.callOp !== 'function') return
  if (refresh) row.usage_done = false
  row.usage_pending = true
  props.callOp(ops.value.usage, { paths: [row.path], refresh }).then((r) => {
    const it = r && r.ok === true && r.data && (r.data.items || [])[0]
    applyUsageToRow(row, it)
    if (!it || !it.ok) {
      ElMessage.error((r && r.error) || (it && it.error) || '空间占用统计失败')
    }
    if (sortState.prop === 'size' && sortState.order) applySort(false)
  }).catch((e) => {
    row.usage_pending = false
    row.usage_done = false
    ElMessage.error(e.message || String(e))
  })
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

// ---- 排序：自定义排序，根层和已展开的子层同步重排 ----
function defaultCompare(a, b) {
  const ad = !!a.is_dir
  const bd = !!b.is_dir
  if (ad !== bd) return ad ? -1 : 1
  return String(a.name || '').localeCompare(String(b.name || ''), 'zh', { numeric: true })
}
function compareRows(a, b) {
  if (!sortState.prop || !sortState.order) return defaultCompare(a, b)
  let v = 0
  if (sortState.prop === 'name') {
    v = String(a.name || '').localeCompare(String(b.name || ''), 'zh', { numeric: true })
  }
  else if (sortState.prop === 'type') {
    v = String(a.type || '').localeCompare(String(b.type || ''))
  }
  else if (sortState.prop === 'size') {
    // 目录与文件分组：目录在前（已统计的按占用排，未统计的排后面），文件按大小排；
    // 大小相同的按名称排，避免切换排序时顺序抖动。
    const ad = !!a.is_dir
    const bd = !!b.is_dir
    if (ad !== bd) return ad ? -1 : 1
    const au = ad && !a.usage_done
    const bu = bd && !b.usage_done
    if (au !== bu) return au ? 1 : -1
    const av = rowSizeValue(a)
    const bv = rowSizeValue(b)
    if (av === bv) return String(a.name || '').localeCompare(String(b.name || ''), 'zh', { numeric: true })
    return sortState.order === 'descending' ? (bv - av) : (av - bv)
  }
  else if (sortState.prop === 'mtime_ms') {
    v = (Number(a.mtime_ms) || 0) - (Number(b.mtime_ms) || 0)
  }
  return sortState.order === 'descending' ? -v : v
}
function sortRows(rows) {
  const arr = (rows || []).slice()
  arr.sort(compareRows)
  return arr
}
function onSortChange(e) {
  sortState.prop = (e && e.order && e.prop) || ''
  sortState.order = (e && e.order) || ''
  applySort()
}
// resetPage=false 用于统计占用等数据更新后的重排：停留在当前页，不把用户甩回第一页
function applySort(resetPage = true) {
  if (resetPage) treePage.value = 1
  treeData.value = sortRows(treeData.value)
  for (const [path, rows] of dirChildren.entries()) {
    const sorted = sortRows(rows)
    dirChildren.set(path, sorted)
    if (tableRef.value && tableRef.value.updateKeyChildren) {
      tableRef.value.updateKeyChildren(path, sorted)
    }
  }
}

// ---- 目录读取：根层与懒加载子层共用 ----
async function fetchDir(path) {
  const r = await props.callOp(ops.value.list, { path })
  if (!r || r.ok !== true) throw new Error((r && r.error) || '读取目录失败')
  return r.data || {}
}

function loadDir(path) {
  if (dirChildren.has(path)) return Promise.resolve(dirChildren.get(path))
  if (dirPromises.has(path)) return dirPromises.get(path)
  const p = fetchDir(path).then((d) => {
    const rows = sortRows((d.entries || []).map(mapEntry))
    dirChildren.set(path, rows)
    dirPromises.delete(path)
    return rows
  }).catch((e) => {
    dirPromises.delete(path)
    throw e
  })
  dirPromises.set(path, p)
  return p
}

function loadChildren(row, treeNode, resolve) {
  const path = row && row.path
  if (!path) { resolve([]); return }
  loadDir(path).then((rows) => {
    resolve(rows)
    // 已选中的目录展开后，新加载的下级行自动全选
    if (isRowSelected(row)) {
      nextTick(() => {
        for (const ch of rows) setRowChecked(ch, true)
      })
    }
  }).catch((e) => {
    ElMessage.error('读取 ' + path + ' 失败：' + (e.message || String(e)))
    resolve([])
  })
}

function clearDirCache() {
  dirChildren.clear()
  dirPromises.clear()
}

// 换根目录/刷新时清空 el-table 内部的懒加载缓存与展开态，避免旧目录的子项串到新列表
function resetTableTreeState() {
  const table = tableRef.value
  const store = table && table.store
  if (!store) return
  const states = store.states
  if (states.lazyTreeNodeMap) states.lazyTreeNodeMap.value = {}
  if (states.expandRowKeys) states.expandRowKeys.value = []
  if (store.updateTreeData) store.updateTreeData(true)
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
  lastSelPath = ''
  treeErr.value = ''
  clearDirCache()
  if (!props.available) {
    treeData.value = []
    treeTotal.value = 0
    treeTruncated.value = false
    return
  }
  const seq = ++loadSeq
  treePage.value = 1
  treeLoading.value = true
  try {
    const d = await fetchDir(target)
    if (seq !== loadSeq) return
    treeData.value = sortRows((d.entries || []).map(mapEntry))
    treeTotal.value = Number(d.total) || treeData.value.length
    treeTruncated.value = !!d.truncated
    nextTick(() => {
      if (tableRef.value) {
        resetTableTreeState()
        tableRef.value.clearSelection()
        tableRef.value.setCurrentRow(null)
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

function jumpTo() {
  const p = normPath(jumpPath.value)
  if (!p) {
    ElMessage.warning('请输入以 / 开头的绝对路径')
    jumpPath.value = currentPath.value
    return
  }
  loadRoot(p)
}
function onSelectionChange(rows) {
  selectedRows.value = rows || []
}
function clearSelection() {
  selectedRows.value = []
  if (tableRef.value) tableRef.value.clearSelection()
}

function showCtxMenu(x, y) {
  ctxPoint.x = x
  ctxPoint.y = y
  nextTick(() => {
    const menu = ctxMenuRef.value
    if (!menu) return
    menu.handleOpen()
    // 菜单已打开时 Element 不会自己重算虚拟锚点位置：换节点/换位置后补一次重排
    nextTick(() => {
      const tooltip = menu.popperRef
      if (tooltip && tooltip.updatePopper) tooltip.updatePopper()
    })
  })
}
function openNodeMenu(e, data) {
  if (!data) return
  ctxMode.value = 'node'
  ctxData.value = data
  if (tableRef.value) tableRef.value.setCurrentRow(data)
  showCtxMenu(e.clientX, e.clientY)
}
function openDirMenu(e) {
  ctxMode.value = 'dir'
  ctxData.value = null
  showCtxMenu(e.clientX, e.clientY)
}
function onRowContextMenu(row, column, event) {
  if (event) {
    event.preventDefault()
    event.stopPropagation()
  }
  openNodeMenu(event, row)
}
function onRowDblclick(row) {
  openNode(row)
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
  attr.path = data.path || ''
  attr.data = null
  attr.err = ''
  attr.usage = null
  attr.usageLoading = false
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

function loadAttrUsage() {
  if (!attr.path || attr.usageLoading) return
  const seq = attrSeq
  attr.usageLoading = true
  props.callOp(ops.value.usage, { paths: [attr.path], refresh: true }).then((u) => {
    if (seq !== attrSeq) return
    const it = u && u.ok === true && u.data && (u.data.items || [])[0]
    if (it && it.ok) attr.usage = it
  }).catch(() => {}).finally(() => {
    if (seq === attrSeq) attr.usageLoading = false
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

function purgeDirCache(path) {
  const prefix = path === '/' ? '/' : path + '/'
  for (const key of Array.from(dirChildren.keys())) {
    if (key === path || key.startsWith(prefix)) dirChildren.delete(key)
  }
  for (const key of Array.from(dirPromises.keys())) {
    if (key === path || key.startsWith(prefix)) dirPromises.delete(key)
  }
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
    for (const p of deleted) purgeDirCache(p)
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
    for (const p of movedPaths) purgeDirCache(p)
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
    if (!dirChildren.has(dir)) continue
    try {
      const d = await fetchDir(dir)
      const rows = sortRows((d.entries || []).map(mapEntry))
      dirChildren.set(dir, rows)
      if (tableRef.value && tableRef.value.updateKeyChildren) {
        tableRef.value.updateKeyChildren(dir, rows)
      }
    } catch (e) {
      // 子目录内容刷新失败时保留原列表，下次展开/刷新会重取
    }
  }
}

function findRow(path) {
  if (!path) return null
  for (const r of treeData.value) {
    if (r && r.path === path) return r
  }
  for (const rows of dirChildren.values()) {
    for (const r of rows) {
      if (r && r.path === path) return r
    }
  }
  return null
}

function toggleExpand(data) {
  if (!data || !data.is_dir || !tableRef.value) return
  tableRef.value.toggleRowExpansion(data)
}

async function expandAll() {
  if (expanding.value || !tableRef.value) return
  const MAX_DIRS = 200
  const MAX_NODES = 3000
  expanding.value = true
  let dirs = 0
  let nodes = 0
  let truncated = false
  try {
    const walk = async (rows) => {
      for (const row of rows || []) {
        if (!row || !row.is_dir) continue
        if (dirs >= MAX_DIRS || nodes >= MAX_NODES) { truncated = true; return }
        dirs++
        tableRef.value.toggleRowExpansion(row, true)
        let children = []
        try { children = await loadDir(row.path) } catch (e) { children = [] }
        nodes += children.length
        if (nodes >= MAX_NODES) { truncated = true; return }
        await nextTick()
        await walk(children)
      }
    }
    await walk(treeData.value)
    if (truncated) ElMessage.warning('目录较多，仅展开前 ' + MAX_DIRS + ' 个目录')
  } finally {
    expanding.value = false
  }
}

function collapseAll() {
  const table = tableRef.value
  if (!table) return
  const td = (table.store && table.store.states && table.store.states.treeData.value) || {}
  for (const key of Object.keys(td)) {
    if (!td[key].expanded) continue
    const row = findRow(key)
    if (row) table.toggleRowExpansion(row, false)
  }
}

function applyRowCmd(data, cmd) {
  if (!data) return
  if (cmd === 'open') openNode(data)
  else if (cmd === 'open-hex') openFile(data, 'hex')
  else if (cmd === 'open-tail') openFile(data, 'tail')
  else if (cmd === 'props') openProps(data)
  else if (cmd === 'toggle') toggleExpand(data)
  else if (cmd === 'usage') requestUsage(data, true)
  else if (cmd === 'copy-path') copyText(data.path, '路径已复制')
  else if (cmd === 'delete') deleteTargets(targetsFor(data))
  else if (cmd === 'move') openMove(targetsFor(data))
}
function runRowCmd(row, cmd) {
  applyRowCmd(row, cmd)
}

function goUp() {
  if (currentPath.value === '/') return
  loadRoot(parentOf(currentPath.value))
}

function runNodeCmd(cmd) {
  if (cmd === 'refresh') { loadRoot(currentPath.value); return }
  if (cmd === 'go-up') { goUp(); return }
  if (cmd === 'expand-all') { expandAll(); return }
  if (cmd === 'collapse-all') { collapseAll(); return }
  if (cmd === 'clear-selection') { clearSelection(); return }
  if (cmd === 'usage-selected') { usageSelected(); return }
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
  applyRowCmd(ctxData.value, cmd)
}

function initRoot() {
  const p = normPath(props.filter || props.card.root || '/') || '/'
  loadRoot(p)
}
watch(() => props.available, (on) => {
  if (on) initRoot()
  else { treeData.value = []; treeErr.value = ''; clearDirCache() }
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
.ft-crumbs :deep(.el-breadcrumb__item:first-child .el-breadcrumb__separator) { display: none; }
.ft-crumbs :deep(.el-breadcrumb__item:first-child .el-breadcrumb__inner) { margin-right: 4px; }
.ft-crumb-cur { font-size: 12px; color: var(--el-text-color-regular); }
.ft-jump { width: 260px; max-width: 46%; }
.ft-selbar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.ft-empty { padding: 24px 0; text-align: center; }
.ft-alert { margin-bottom: 8px; }
.ft-tree-wrap {
  min-height: 160px;
  overflow: hidden;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 6px;
  background: var(--el-fill-color-blank);
}
.ft-tree-wrap :deep(.el-table) { width: 100%; }
.ft-tree-wrap :deep(.el-table__inner-wrapper::before) { display: none; }
.ft-tree-wrap :deep(.ft-name-col .cell) { display: flex; align-items: center; min-width: 0; }
.ft-node {
  display: flex;
  align-items: center;
  gap: 6px;
  min-width: 0;
  flex: 1 1 auto;
  font-size: 12.5px;
}
.ft-ico { flex: none; color: var(--el-color-info); }
.ft-node.is-dir .ft-ico { color: var(--el-color-warning); }
.ft-node.is-link .ft-ico { color: var(--el-color-primary); }
.ft-name { flex: 1 1 auto; min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.ft-node.is-dir .ft-name { font-weight: 600; }
.ft-inline-size { flex: none; color: var(--el-text-color-secondary); font-size: 11px; }
.ft-size { color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums; }
.ft-size-loading { opacity: .6; font-size: 11px; }
.ft-time { color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums; }
.ft-ops { display: inline-flex; align-items: center; }
.ft-ops :deep(.el-button + .el-button) { margin-left: 4px; }
.ft-foot { margin-top: 6px; }
.ft-notice { margin-top: 10px; }
.ft-dlg-path { word-break: break-all; font-size: 12px; }
.ft-viewer { display: flex; flex-direction: column; gap: 8px; min-height: 0; }
.ft-viewer-bar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.ft-viewer-path { word-break: break-all; }
.ft-viewer-meta { display: flex; gap: 6px; flex-wrap: wrap; }
.ft-viewer-body { min-height: 220px; }
.ft-pager { display: flex; justify-content: center; margin-top: 8px; }
.ft-attr-head { display: flex; align-items: center; gap: 8px; margin: 2px 0 12px; min-width: 0; }
.ft-attr-ico { font-size: 24px; color: var(--el-color-warning); flex: none; }
.ft-attr-name { font-size: 16px; font-weight: 600; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.ft-attr-sec { margin: 14px 0 6px; font-size: 12px; font-weight: 600; color: var(--el-text-color-secondary); }
.ft-attr-sec:first-of-type { margin-top: 0; }
@media (max-width: 760px) {
  .ft-crumb-row { flex-wrap: wrap; }
  .ft-crumb-row .ft-crumbs { flex-basis: 100%; order: 3; }
  .ft-jump { max-width: none; flex: 1 1 200px; width: auto; }
}
</style>

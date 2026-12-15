// 文件管理器（shared/web/fs-ui.js）的弹层宿主：编辑器、图片预览、JSON 查看。
// fs-ui 是独立脚本，只认 window.RtunnelFsUi 的方法；界面全部由这里的 Vue + Element 组件渲染。
import { createApp, reactive } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import FsDialogs from '@/components/FsDialogs.vue'

const ui = reactive({
  editor: {
    open: false, seq: 0, title: '', path: '', name: '', text: '', language: 'text',
    editorUrl: '', canTree: false, onSave: null, onTree: null, onClose: null,
  },
  preview: { open: false, seq: 0, title: '', url: '', alt: '', onClose: null },
  json: { open: false, seq: 0, title: '', text: '', onSource: null, onClose: null },
})

let mounted = false

function ensureMounted() {
  if (mounted) return
  mounted = true
  // ui-allow: 以编程方式挂载 el-dialog 需要宿主节点，弹层与控件本身全部由组件内的 Element 组件渲染
  const host = document.createElement('div')
  host.id = 'rt-fs-ui'
  document.body.appendChild(host)
  createApp(FsDialogs, { ui }).mount(host)
}

function openEditor(opts) {
  opts = opts || {}
  ensureMounted()
  const s = ui.editor
  s.title = opts.title || ''
  s.path = opts.path || ''
  s.name = opts.name || ''
  s.text = opts.text || ''
  s.language = opts.language || 'text'
  s.editorUrl = opts.editorUrl || ''
  s.canTree = !!opts.canTree
  s.onSave = opts.onSave || null
  s.onTree = opts.onTree || null
  s.onClose = opts.onClose || null
  s.seq++
  s.open = true
}

function closeEditor() {
  ui.editor.open = false
}

function openPreview(opts) {
  opts = opts || {}
  ensureMounted()
  const s = ui.preview
  s.title = opts.title || ''
  s.url = opts.url || ''
  s.alt = opts.alt || ''
  s.onClose = opts.onClose || null
  s.seq++
  s.open = true
}

function closePreview() {
  ui.preview.open = false
}

function openJson(opts) {
  opts = opts || {}
  ensureMounted()
  const s = ui.json
  s.title = opts.title || ''
  s.text = opts.text || ''
  s.onSource = opts.onSource || null
  s.onClose = opts.onClose || null
  s.seq++
  s.open = true
}

function closeJson() {
  ui.json.open = false
}

function closeAll() {
  ui.editor.open = false
  ui.preview.open = false
  ui.json.open = false
}

function isModalOpen() {
  return !!(ui.editor.open || ui.preview.open || ui.json.open)
}

function toast(msg, isErr) {
  const text = msg === undefined || msg === null ? '' : String(msg)
  if (!text) return
  ElMessage({
    message: text,
    type: isErr ? 'error' : 'success',
    duration: isErr ? 4200 : 2200,
    showClose: false,
  })
}

function prompt(title, def, opts) {
  opts = opts || {}
  return ElMessageBox.prompt(String(title || ''), '', {
    inputValue: def === undefined || def === null ? '' : String(def),
    inputPlaceholder: opts.placeholder || '',
    confirmButtonText: '确定',
    cancelButtonText: '取消',
    closeOnClickModal: false,
    inputValidator: typeof opts.validate === 'function' ? opts.validate : undefined,
  }).then((r) => (r && r.value !== undefined ? r.value : null)).catch(() => null)
}

// 确认框：opts 沿用 fs-ui.confirmRow 的字段（text / name / tail / ok / danger），
// 拼成一段话交给 ElMessageBox。返回 Promise<boolean>。
function confirm(opts) {
  opts = opts || {}
  let msg = opts.text || ''
  if (opts.name) msg += opts.name
  if (opts.tail) msg += opts.tail
  const danger = opts.danger !== false
  return ElMessageBox.confirm(msg, '', {
    confirmButtonText: opts.ok || '确定',
    cancelButtonText: '取消',
    type: danger ? 'warning' : 'info',
    confirmButtonClass: danger ? 'el-button--danger' : '',
    closeOnClickModal: false,
  }).then(() => true).catch(() => false)
}

export const RtunnelFsUi = {
  toast,
  prompt,
  confirm,
  openEditor,
  closeEditor,
  openPreview,
  closePreview,
  openJson,
  closeJson,
  closeAll,
  isModalOpen,
}

if (typeof window !== 'undefined') window.RtunnelFsUi = RtunnelFsUi

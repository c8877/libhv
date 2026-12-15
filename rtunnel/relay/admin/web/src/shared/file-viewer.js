// 只读查看器（Hex / 尾部 / 文本）的全局入口：界面由 Vue 组件 FileViewer 渲染。
// fs-ui.js 是共享的独立脚本，只认 window.RtunnelFileView 的三个 open* 方法，
// 这里把 Vue 组件挂到 body 上一次，再暴露同一组方法。
import { createApp, reactive } from 'vue'
import FileViewer from '@/components/FileViewer.vue'

export const viewerState = reactive({
  open: false,
  mode: 'hex',
  name: '',
  size: 0,
  opts: null,
  seq: 0,
})

let mounted = false

function ensureMounted() {
  if (mounted) return
  mounted = true
  // ui-allow: 以编程方式挂载 el-dialog 需要宿主节点，弹层与控件本身全部由组件内的 Element 组件渲染
  const host = document.createElement('div')
  host.id = 'rt-file-viewer'
  document.body.appendChild(host)
  createApp(FileViewer, { state: viewerState }).mount(host)
}

function open(mode, opts) {
  opts = opts || {}
  ensureMounted()
  viewerState.mode = mode
  viewerState.name = opts.name || ''
  viewerState.size = Number(opts.size) || 0
  viewerState.opts = opts
  viewerState.seq++
  viewerState.open = true
}

export const RtunnelFileView = {
  openHex: (opts) => open('hex', opts),
  openTail: (opts) => open('tail', opts),
  openText: (opts) => open('text', opts),
  isOpen: () => viewerState.open && !!viewerState.opts,
  close: () => { viewerState.open = false },
}

if (typeof window !== 'undefined') window.RtunnelFileView = RtunnelFileView

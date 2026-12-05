// 把 Vite 的 client 控制台产物内联成单个 HTML，写到 rtunnel/client/web/index.html。
// rtunnel-client 通过 CMake 把该文件嵌入二进制，控制台不依赖任何外部静态资源。
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const here = path.dirname(fileURLToPath(import.meta.url))
const webRoot = path.resolve(here, '..')
const dist = path.resolve(webRoot, '../../../client/web/client-dist')
const outFile = path.resolve(webRoot, '../../../client/web/index.html')

function readDist(ref) {
  const clean = String(ref).replace(/^\.?\//, '')
  const p = path.resolve(dist, clean)
  if (!p.startsWith(dist + path.sep)) throw new Error('非法资源路径: ' + ref)
  return fs.readFileSync(p, 'utf8')
}

const entry = ['index.html', 'client.html'].map((f) => path.join(dist, f)).find((f) => fs.existsSync(f))
if (!entry) throw new Error('找不到 client 控制台入口 HTML: ' + dist)
let html = fs.readFileSync(entry, 'utf8')

// modulepreload 对内联后的单文件没有意义
html = html.replace(/\s*<link[^>]+rel="modulepreload"[^>]*>/g, '')

// 内联样式
html = html.replace(/<link[^>]+rel="stylesheet"[^>]+href="([^"]+)"[^>]*>/g, (m, href) => {
  const css = readDist(href)
  return '<style>\n' + css.replace(/<\/style/gi, '<\\/style') + '\n</style>'
})

// 内联入口脚本（单入口 + inlineDynamicImports，不会有额外 chunk）
html = html.replace(/<script[^>]+src="([^"]+)"[^>]*><\/script>/g, (m, src) => {
  const js = readDist(src)
  return '<script type="module">\n' + js.replace(/<\/script/gi, '<\\/script') + '\n</script>'
})

const banner = '<!-- 构建产物：源码在 rtunnel/relay/admin/web/src/client，' +
  '执行 (cd rtunnel/relay/admin/web && npm run build:client) 生成，不要手改 -->\n'
if (!html.includes('构建产物：源码在')) html = html.replace('<!doctype html>', '<!doctype html>\n' + banner)

fs.writeFileSync(outFile, html)
const size = Buffer.byteLength(html)
console.log('wrote ' + path.relative(process.cwd(), outFile) + ' (' + (size / 1024).toFixed(1) + ' KB)')

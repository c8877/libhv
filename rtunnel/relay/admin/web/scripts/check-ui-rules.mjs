// 校验管理台前端不要重复实现 Element Plus 已有的能力。
// 用法：cd relay/admin/web && npm run check:ui
//
// 规则见仓库根目录 AGENTS.md「前端（管理台）组件规则」。
// Element 确实没有对应能力时，用下面两种注释显式放行，并写清原因：
//   <!-- ui-allow: 原因 -->                     单行
//   <!-- ui-allow-begin: 原因 --> ... <!-- ui-allow-end -->   成块
// 脚本区放行用 // ui-allow: 原因（.vue 的模板规则和 .js 的 DOM 规则都会检查）
import { existsSync, readFileSync, readdirSync, statSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { dirname, join, relative, resolve } from 'node:path'

const here = dirname(fileURLToPath(import.meta.url))
const srcDir = resolve(here, '../src')
const sharedWebDir = resolve(here, '../../../../shared/web')

// shared/web 是本地页/管理台共用的渲染内核（Shadow DOM 树/表格/编辑器 bundle）。
// 只允许下面这两份手写内核留在规则之外，新增文件仍会被检查；弹层/表单/按钮必须用 Element。
const KERNEL_ALLOW = {
  'shared/web/fs-ui.js': '文件管理器渲染内核：树形/大目录表格与右键菜单；编辑器/预览/JSON 查看弹层已由 Vue+Element 组件提供',
  'shared/web/table-ui.js': '表格排序状态/比较/箭头工具；页面表格本身由 Element 渲染',
  'shared/web/fs-core.js': '文件管理纯逻辑内核（路径/排序/选中集合），无 DOM，由 fs-ui.js 调用并有 check-fs-core.mjs 单测',
}
const generated = new Set(['shared/web/cm-editor.bundle.js'])

const rules = [
  {
    id: 'raw-form-control',
    scope: 'template',
    re: /<(input|select|textarea)\b/g,
    what: '原生表单控件',
    fix: '改用 el-input / el-select / el-date-picker / el-switch',
  },
  {
    id: 'raw-table',
    scope: 'template',
    re: /<table\b/g,
    what: '手写 table',
    fix: '改用 el-table；文档展示表用 ui-allow 标注',
  },
  {
    id: 'raw-button',
    scope: 'template',
    re: /<button\b/g,
    what: '原生 button',
    fix: '改用 el-button',
  },
  {
    id: 'pseudo-control',
    scope: 'template',
    re: /\brole="(button|tab|checkbox|radio|switch|menuitem|option)"/g,
    what: 'ARIA 伪控件',
    fix: '改用 el-button / el-tabs / el-checkbox / el-radio / el-switch',
  },
  {
    id: 'custom-overlay',
    scope: 'template',
    re: /class="[^"]*\b(modal|overlay|mask)\b[^"]*"/g,
    what: '自定义遮罩/弹层',
    fix: '改用 el-dialog / el-drawer / el-popover',
  },
  {
    id: 'manual-dom',
    scope: 'file',
    re: /\bdocument\.createElement\b|\.innerHTML\s*=|insertAdjacentHTML\b/g,
    what: '手写 DOM',
    fix: '改用模板和响应式状态；下载等浏览器能力用 ui-allow 标注',
  },
  {
    id: 'handrolled-progress',
    scope: 'template',
    re: /<div[^>]*class="[^"]*\b(?:[a-z0-9_-]*-)?(?:bar-fill|bar-track|progress-fill|progress-track)\b[^"]*"|role="progressbar"/g,
    what: '手绘进度条',
    fix: '改用 el-progress；不确定进度用 indeterminate，文字用 format / text-inside',
  },
  {
    id: 'handrolled-stat',
    scope: 'template',
    re: /class="[^"]*\bstat-(?:value|label|num|number|title|v|l)\b[^"]*"/g,
    what: '手绘统计指标块',
    fix: '改用 el-statistic（布局用 el-row / el-col / el-card）',
  },
  {
    id: 'handrolled-segmented',
    scope: 'template',
    re: /<el-check-tag\b/g,
    what: '用 el-check-tag 拼切换按钮组',
    fix: '改用 el-segmented（分组切换/单选分段）',
  },
  {
    id: 'page-setinterval',
    scope: 'file',
    re: /\bsetInterval\s*\(/g,
    what: '页面自写 setInterval 轮询',
    fix: '改用 shared/useVisiblePoll.js（或 usePolling），页面只声明要刷新什么',
    only: (rel) => rel.startsWith('pages/') || rel.startsWith('client/'),
  },
  {
    id: 'table-inner-scroll',
    scope: 'template',
    re: /<el-table\b[^>]*\b:?max-height\s*=/g,
    what: '表格固定高度后在页内二次滚动',
    fix: '去掉 max-height，按每页 10 行分页（el-pagination）',
  },
]

function walk(dir) {
  const out = []
  for (const name of readdirSync(dir)) {
    const p = join(dir, name)
    const st = statSync(p)
    if (st.isDirectory()) out.push(...walk(p))
    else if (name.endsWith('.vue') || name.endsWith('.js')) out.push(p)
  }
  return out
}

const violations = []

const files = [
  ...walk(srcDir).map((f) => ({ file: f, rel: relative(srcDir, f) })),
  ...walk(sharedWebDir)
    .map((f) => ({ file: f, rel: 'shared/web/' + relative(sharedWebDir, f) }))
    .filter((x) => !generated.has(x.rel) && !KERNEL_ALLOW[x.rel]),
]

for (const { file, rel } of files) {
  const text = readFileSync(file, 'utf8')
  const lines = text.split('\n')
  const tplStart = text.indexOf('<template>')
  const tplEnd = text.lastIndexOf('</template>')
  const lineStarts = []
  let pos = 0
  for (const line of lines) {
    lineStarts.push(pos)
    pos += line.length + 1
  }
  const lineOf = (index) => {
    let lo = 0
    let hi = lineStarts.length - 1
    while (lo < hi) {
      const mid = (lo + hi + 1) >> 1
      if (lineStarts[mid] <= index) lo = mid
      else hi = mid - 1
    }
    return lo + 1
  }

  // 同一行，或紧挨着的上一行（模板里注释只能写在标签上面）
  const allowedLine = (n) =>
    (lines[n - 1] || '').includes('ui-allow:') || (lines[n - 2] || '').includes('ui-allow:')

  // 成块放行：ui-allow-begin 到 ui-allow-end 之间
  const blockAllow = new Array(lines.length + 1).fill(false)
  let depth = 0
  lines.forEach((line, i) => {
    if (line.includes('ui-allow-begin')) depth++
    blockAllow[i + 1] = depth > 0
    if (line.includes('ui-allow-end')) depth = Math.max(0, depth - 1)
  })

  for (const rule of rules) {
    if (rule.only && !rule.only(rel)) continue
    if (rule.scope === 'template' && (tplStart < 0 || tplEnd < 0)) continue
    for (const m of text.matchAll(rule.re)) {
      if (rule.scope === 'template' && (m.index < tplStart || m.index > tplEnd)) continue
      const line = lineOf(m.index)
      if (allowedLine(line) || blockAllow[line]) continue
      violations.push({
        file: rel,
        line,
        rule: rule.id,
        what: rule.what,
        fix: rule.fix,
        snippet: (lines[line - 1] || '').trim().slice(0, 100),
      })
    }
  }
}

// 列表页有 el-table 就必须有 el-pagination（分页本地切片或服务端分页）
for (const { file, rel } of files) {
  if (!(rel.startsWith('pages/') || rel.startsWith('client/pages/'))) continue
  const text = readFileSync(file, 'utf8')
  if (/<el-table\b/.test(text) && !/<el-pagination\b/.test(text)) {
    violations.push({
      file: rel,
      line: 1,
      rule: 'list-page-pagination',
      what: '列表页没有分页',
      fix: '用 shared/usePaged.js 切页并渲染 el-pagination（每页 20 条）',
      snippet: '(page missing el-pagination)',
    })
  }
}

if (violations.length) {
  console.error(`[ui-rules] 发现 ${violations.length} 处重复实现 Element 已有能力：`)
  for (const v of violations) {
    console.error(`\n  ${v.file}:${v.line}  ${v.what}`)
    console.error(`    ${v.snippet}`)
    console.error(`    -> ${v.fix}`)
  }
  console.error('\n规则见 AGENTS.md「前端（管理台）组件规则」。确认 Element 无对应能力时用 ui-allow 注释放行。')
  process.exit(1)
}

for (const rel of Object.keys(KERNEL_ALLOW)) {
  if (!existsSync(resolve(here, '../../../../', rel))) {
    console.error(`[ui-rules] 内核白名单里的 ${rel} 已不存在，请从 KERNEL_ALLOW 删掉`)
    process.exit(1)
  }
}
console.log('[ui-rules] OK: 管理台与共享内核未发现重复实现 Element 能力的代码')

// 校验 src/shared/api-docs.js 与 relay/admin/backend/*.cpp 是否对表，
// 同时守住三条权限约定：
//
//   1. /api 路由必须经 onRoute/onRoleRoute/onActorRoute/onActionRoute(onRouteAsync 等同族)注册，
//      并且资源键非空（只要求登录的写 "auth"）。
//   2. 裸 service->Handle 只允许白名单里的例外（需要闭包传字面量参数的场景），
//      新增必须先想清楚是不是能换成装饰器。
//   3. onPublicRoute 只允许公开端点（初始化/登录/安装脚本），防止把需要鉴权的接口
//      误标成「免登录」。
//
// 用法：cd relay/admin/web && npm run check:docs
import { readFileSync, readdirSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { dirname, resolve } from 'node:path'
import { DOCS } from '../src/shared/api-docs.js'

const here = dirname(fileURLToPath(import.meta.url))
// 端点按模块注册（每个 api_*.cpp 末尾有自己的 registerXxxRoutes），所以全目录扫一遍
const backendDir = resolve(here, '../../backend')

// 白名单：文件 | 方法 路径。新增条目要写清为什么装饰器表达不了。
const RAW_ALLOW = new Set([
  'api_files.cpp|POST /api/v1/files/:name', // 按 action 分支处理，需要闭包
  'api_permission.cpp|POST /api/v1/permission/dict/ports/batch-delete', // 字典批量，需额外字面量
  'api_permission.cpp|POST /api/v1/permission/dict/ttys/batch-delete',
  'api_permission.cpp|POST /api/v1/permission/dict/ports/batch',
  'api_permission.cpp|POST /api/v1/permission/dict/ttys/batch',
  'api_permission.cpp|PUT /api/v1/permission/dict/ports/:id',
  'api_permission.cpp|PUT /api/v1/permission/dict/ttys/:id',
  'api_permission.cpp|DELETE /api/v1/permission/dict/ports/:id',
  'api_permission.cpp|DELETE /api/v1/permission/dict/ttys/:id',
  'api_relay_plugins.cpp|POST /api/v1/relay-plugins/:id/call', // 读 op 不写审计、写 op 单独写审计，需绕开 onRoute 的写接口审计校验
  'admin_routes.cpp|GET /api/v1/openapi.json', // 静态文件，不涉及账号数据
])

// 免登录端点的完整集合（方法 + 路径）。新增会失败，逼着先想清楚。
const PUBLIC_ALLOW = new Set([
  'GET /install/:token',
  'GET /install/:token/pkg',
  'POST /install/:token/register',
  'GET /download/:token', // 一次性 agent 下载：鉴权与时效都在随机令牌 + 过期参数里

  'GET /api/v1/setup/status',
  'POST /api/v1/setup',
  'POST /api/v1/login',
  'POST /api/v1/logout',
])

const WRAPPERS = 'onRoute|onRoleRoute|onActorRoute|onActionRoute|onRouteAsync|onRoleRouteAsync|onActorRouteAsync'

const ignore = (method, path) =>
  path === '/' ||
  path.startsWith('/assets/') ||
  path.startsWith('/api/v1/setup') ||
  path === '/api/v1/login' ||
  path === '/api/v1/logout' ||
  path === '/api/v1/openapi.json' ||
  path.startsWith('/api/v1/admin-tokens') ||
  path.startsWith('/device/')

const key = (method, path) => method.toUpperCase() + ' ' + path

const routes = new Map() // 文档对表用（去重）
const addRoute = (method, path) => {
  if (!ignore(method, path)) routes.set(key(method, path), { method, path })
}
const rawSites = []
const pubSites = []
const emptyNeed = []

const lineOf = (text, idx) => text.slice(0, idx).split('\n').length
const S = String.raw`\s*` // 允许换行，注册写法有单行也有多行

// 后端按功能域分了子目录（core/ web/ auth/ device/ ...），递归扫
const walk = (dir, rel = '') => readdirSync(resolve(dir, rel), { withFileTypes: true })
  .flatMap((e) => (e.isDirectory() ? walk(dir, rel + e.name + '/') : [rel + e.name]))

for (const relPath of walk(backendDir).filter((f) => f.endsWith('.cpp'))) {
  const file = relPath.split('/').pop()   // 白名单与报错仍用文件名
  const text = readFileSync(resolve(backendDir, relPath), 'utf8')

  // onRoute(d, "need", "METHOD", "/path", handler) 及其同族
  const wrapperRe = new RegExp(
    String.raw`\b(${WRAPPERS})\(${S}[A-Za-z_][\w:]*${S},${S}"([^"]*)"${S},${S}"([A-Z]+)"${S},${S}"([^"]+)"`,
    'g',
  )
  for (const m of text.matchAll(wrapperRe)) {
    addRoute(m[3], m[4])
    if (m[2] === '' && m[4].startsWith('/api/')) {
      emptyNeed.push({ file, line: lineOf(text, m.index), method: m[3], path: m[4], helper: m[1] })
    }
  }

  // 免登录端点
  const pubRe = new RegExp(
    String.raw`\bonPublicRoute\(${S}[A-Za-z_][\w:]*${S},${S}"([A-Z]+)"${S},${S}"([^"]+)"`,
    'g',
  )
  for (const m of text.matchAll(pubRe)) {
    addRoute(m[1], m[2])
    pubSites.push({ file, line: lineOf(text, m.index), method: m[1], path: m[2] })
  }

  // 裸 Handle（service_.Handle / service->Handle / d.service->Handle）
  const rawRe = new RegExp(
    String.raw`\bservice_?(?:->|\.)Handle\(${S}"([A-Z]+)"${S},${S}"([^"]+)"`,
    'g',
  )
  for (const m of text.matchAll(rawRe)) {
    addRoute(m[1], m[2])
    rawSites.push({ file, line: lineOf(text, m.index), method: m[1], path: m[2] })
  }
}

const documented = new Map()
for (const d of DOCS) {
  if (ignore(d.method, d.path)) continue
  // /device/* 在路由里按 6 个方法注册，文档合并成一条
  documented.set(key(d.method, d.path), d)
}

const missing = [...routes.values()].filter((r) => !documented.has(key(r.method, r.path)))
const stale = [...documented.values()].filter((d) => !routes.has(key(d.method, d.path)))
const deviceDoc = DOCS.some((d) => d.path.startsWith('/device/'))

const badRaw = rawSites.filter(
  (s) => s.path.startsWith('/api/') && !RAW_ALLOW.has(`${s.file}|${key(s.method, s.path)}`),
)
const badPub = pubSites.filter((s) => !PUBLIC_ALLOW.has(key(s.method, s.path)))

const fail = (title, rows, hint) => {
  console.error(`\n${title}`)
  for (const r of rows) console.error(`  ${r.file}:${r.line}  ${r.method} ${r.path}`)
  if (hint) console.error(`  ${hint}`)
}

let bad = false
if (missing.length || stale.length || !deviceDoc) {
  console.error('[api-docs] 与后端路由不一致')
  if (missing.length) {
    console.error('\n文档缺少以下接口：')
    for (const r of missing) console.error(`  ${r.method} ${r.path}`)
  }
  if (stale.length) {
    console.error('\n文档里有、路由里没有：')
    for (const d of stale) console.error(`  ${d.method} ${d.path}`)
  }
  if (!deviceDoc) console.error('\n文档缺少 /device/{devid}/{port}/* 反代说明')
  bad = true
}
if (badRaw.length) {
  fail('[api-docs] 手写 service->Handle 只允许白名单里的例外', badRaw,
       '能换成 onRoute/onRoleRoute/onActorRoute 的请换掉；确实要闭包传参，在脚本的 RAW_ALLOW 里登记原因')
  bad = true
}
if (badPub.length) {
  fail('[api-docs] onPublicRoute 只允许登录/初始化/安装脚本', badPub,
       '需要鉴权的接口用 onRoute 并给资源键；公开端点要新增，先改脚本里的 PUBLIC_ALLOW')
  bad = true
}
if (emptyNeed.length) {
  fail('[api-docs] 装饰器里的资源键为空', emptyNeed,
       '只要求登录的写 "auth"，其余写具体资源键（如 "agents:read"）')
  bad = true
}
if (bad) process.exit(1)

console.log(
  `[api-docs] OK: 路由 ${routes.size} 条，文档 ${documented.size} 条（另有 /device/* 合并说明）；` +
    `手写例外 ${rawSites.filter((s) => s.path.startsWith('/api/')).length} 处，公开端点 ${pubSites.length} 个`,
)

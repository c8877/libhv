// 校验 src/shared/api-docs.js 与 relay/admin/backend/*.cpp 是否对表。
// 用法：cd relay/admin/web && npm run check:docs
//
// 只比较 method + path 是否存在，不校验角色（角色在 handler 里还可能二次判断）。
// 忽略：静态资源、登录/初始化、API Token 自身管理（文档中以「不可用」说明）、/device/* 反代（文档合并为一条）。
import { readFileSync, readdirSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { dirname, resolve } from 'node:path'
import { DOCS } from '../src/shared/api-docs.js'

const here = dirname(fileURLToPath(import.meta.url))
// 端点按模块注册（每个 api_*.cpp 末尾有自己的 registerXxxRoutes），所以全目录扫一遍
const backendDir = resolve(here, '../../backend')
const src = readdirSync(backendDir)
  .filter((f) => f.endsWith('.cpp'))
  .map((f) => readFileSync(resolve(backendDir, f), 'utf8'))
  .join('\n')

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

const routes = new Map()
const add = (method, path) => {
  if (!ignore(method, path)) routes.set(key(method, path), { method, path })
}

// 注册写法有新有旧，五种都要认（迁移过程中并存）：
//   service_.Handle("METHOD", "/path", ...)                成员函数里直接用 HttpService
//   access/on(need, "METHOD", "/path", handler)             带资源键的辅助
//   onXxxRoute(d, need, "METHOD", "/path", handler)         迁移成自由函数后的辅助
//   onPublicRoute(d, "METHOD", "/path", handler)            无需登录的公开端点（一键安装）
//   d.service->Handle("METHOD", "/path", handler)           需要自定义分发时
for (const m of src.matchAll(/service_\.Handle\(\s*"([A-Z]+)"\s*,\s*"([^"]+)"/g)) {
  add(m[1], m[2])
}
for (const m of src.matchAll(
  /\b(?:access|on|onRoute|onRoleRoute|onRouteAsync|onRoleRouteAsync|onActorRoute|onActionRoute)\(\s*(?:[A-Za-z_]+\s*,\s*)?"[^"]*"\s*,\s*"([A-Z]+)"\s*,\s*"([^"]+)"/g,
)) {
  add(m[1], m[2])
}
for (const m of src.matchAll(/\bservice(?:->|\.)Handle\(\s*"([A-Z]+)"\s*,\s*"([^"]+)"/g)) {
  add(m[1], m[2])
}
for (const m of src.matchAll(/\bonPublicRoute\(\s*[A-Za-z_]+\s*,\s*"([A-Z]+)"\s*,\s*"([^"]+)"/g)) {
  add(m[1], m[2])
}
// 兜底：多行书写的注册
for (const m of src.matchAll(
  /\b(?:access|on|onRoute|onRoleRoute|onRouteAsync|onRoleRouteAsync|onActorRoute|onActionRoute)\(\s*\n\s*(?:[A-Za-z_]+\s*,\s*\n\s*)?"[^"]*"\s*,\s*\n\s*"([A-Z]+)"\s*,\s*\n\s*"([^"]+)"/g,
)) {
  add(m[1], m[2])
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
  process.exit(1)
}

console.log(`[api-docs] OK: 路由 ${routes.size} 条，文档 ${documented.size} 条（另有 /device/* 合并说明）`)

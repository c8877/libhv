// client 本地控制台的 API：只连 rtunnel-client 自己的 /api/v1。
// 控制台令牌只放本标签页的 sessionStorage；启动参数里的 ?token= 会立即收进
// sessionStorage 并从地址栏抹掉，避免被复制/留在浏览器历史里。
const TOKEN_KEY = 'rtunnel-web-token'

export function readTokenFromQuery() {
  const q = new URLSearchParams(location.search)
  const t = q.get('token')
  if (!t) return
  sessionStorage.setItem(TOKEN_KEY, t)
  q.delete('token')
  history.replaceState(null, '', location.pathname + (q.toString() ? '?' + q.toString() : '') + location.hash)
}

export function getToken() {
  return sessionStorage.getItem(TOKEN_KEY) || ''
}

export function setToken(t) {
  if (t) sessionStorage.setItem(TOKEN_KEY, t)
  else sessionStorage.removeItem(TOKEN_KEY)
}

export async function api(path, opt = {}) {
  const method = String(opt.method || 'GET').toUpperCase()
  const headers = { Accept: 'application/json' }
  if (opt.body !== undefined) headers['Content-Type'] = 'application/json'
  const token = getToken()
  if (token) headers['X-Rtunnel-Token'] = token

  const resp = await fetch('api/v1/' + path, {
    method,
    headers,
    body: opt.body === undefined ? undefined : JSON.stringify(opt.body),
    cache: 'no-store',
  })
  let body = null
  try { body = await resp.json() } catch (e) { /* 非 JSON 错误体 */ }

  if (resp.status === 401) {
    const err = new Error('需要访问令牌')
    err.status = 401
    throw err
  }
  if (!resp.ok || (body && body.ok === false)) {
    const err = new Error((body && body.error) || 'HTTP ' + resp.status)
    err.status = resp.status
    throw err
  }
  return body || {}
}


// ---------------------------------------------------------------- 插件（本机客户端插件）
export const pluginApi = {
  list: () => api('plugins'),
  schema: (id) => api('plugins/' + encodeURIComponent(id) + '/schema'),
  doc: (id) => api('plugins/' + encodeURIComponent(id) + '/doc'),
  call: (id, op, params) =>
    api('plugins/' + encodeURIComponent(id) + '/call', { method: 'POST', body: { op, params: params || {} } }),
  install: (payload) => api('plugins/install', { method: 'POST', body: payload }),
  action: (id, action, version) =>
    api('plugins/' + encodeURIComponent(id) + '/action', { method: 'POST', body: { action, version: version || '' } }),
  rescan: () => api('plugins/rescan', { method: 'POST', body: {} }),
}

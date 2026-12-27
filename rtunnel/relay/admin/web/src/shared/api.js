// 管理接口封装：统一 JSON、错误消息与 401 跳登录
// 设备本地页（src/local/main.js）会安装一个适配器，把 /api/v1/agents/<devid>/*
// 映射到 agent 自己暴露的 /api/v1/*，管理台不设置适配器，行为不变。
import { reportFail, reportOk } from './conn.js'

let onUnauthorized = null
let adapter = null
// 最近一次管理接口响应的请求 id：错误提示和 WebSocket 建连都用它关联日志
let lastRequestId = ''

// 给 WS 地址补 rid：relay 侧据此把「页面请求 → WS 建流 → 设备 OPEN」串成一条
export function withRequestId(url) {
  if (!lastRequestId) return url
  return url + (url.includes('?') ? '&' : '?') + 'rid=' + encodeURIComponent(lastRequestId)
}

export function setApiAdapter(fn) {
  adapter = fn
}

export function setUnauthorizedHandler(fn) {
  onUnauthorized = fn
}

async function req(path, opt = {}) {
  if (adapter) return adapter(path, opt)
  const headers = Object.assign({ 'X-Requested-With': 'fetch' }, opt.headers || {})
  let r
  try {
    r = await fetch(path, Object.assign({ cache: 'no-store' }, opt, { headers }))
  } catch (e) {
    // fetch 只在网络层失败时抛错；HTTP 4xx/5xx 都说明 relay 可达。
    // 浏览器的 "Failed to fetch" 对用户没有意义，统一成一句能指导排查的话。
    const err = new Error('无法连接服务器，请检查网络或 relay 是否在运行')
    err.network = true
    err.cause = e
    reportFail(err)
    throw err
  }
  reportOk()
  const rid = r.headers.get('X-Request-Id') || ''
  if (rid) lastRequestId = rid
  if (r.status === 401) {
    if (onUnauthorized) onUnauthorized()
    const err = new Error('未登录或会话已过期')
    err.status = 401
    err.rid = rid
    throw err
  }
  if (!r.ok) {
    let msg = 'HTTP ' + r.status
    try {
      const j = await r.json()
      if (j && j.error) msg = j.error
    } catch (e) { /* 非 JSON 错误体 */ }
    // 网关错误（nginx/反代连不上 relay）算连接异常；业务 4xx/5xx 不算
    if (r.status >= 502 && r.status <= 504) reportFail(new Error(msg))
    // 把 rid 带进提示：用户截图就能定位到具体请求
    if (rid) msg += '（rid=' + rid + '）'
    const err = new Error(msg)
    err.status = r.status
    err.rid = rid
    throw err
  }
  try {
    return await r.json()
  } catch (e) {
    return null
  }
}

export const Api = {
  get: (p) => req(p),
  post: (p, body) => req(p, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body || {}),
  }),
  put: (p, body) => req(p, {
    method: 'PUT',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body || {}),
  }),
  patch: (p, body) => req(p, {
    method: 'PATCH',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body || {}),
  }),
  del: (p) => req(p, { method: 'DELETE' }),
  upload: (p, body, mime) => req(p, {
    method: 'POST',
    headers: { 'Content-Type': mime || 'application/octet-stream' },
    body,
  }),
}

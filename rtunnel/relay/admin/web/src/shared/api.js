// 管理接口封装：统一 JSON、错误消息与 401 跳登录
// 设备本地页（src/local/main.js）会安装一个适配器，把 /api/v1/agents/<devid>/*
// 映射到 agent 自己暴露的 /api/v1/*，管理台不设置适配器，行为不变。
let onUnauthorized = null
let adapter = null
// 最近一次管理接口响应的请求 id：错误提示和 WebSocket 建连都用它关联日志
let lastRequestId = ''

export function currentRequestId() {
  return lastRequestId
}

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
  const r = await fetch(path, Object.assign({ cache: 'no-store' }, opt, { headers }))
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
  del: (p) => req(p, { method: 'DELETE' }),
}

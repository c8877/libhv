// 设备本地页写操作令牌：优先取 URL 的 ?token=，其次取会话里记住的值。
// 由 agent 自动生成并落盘 0600，管理台打开本地页时也会带上。
export function localWebToken() {
  if (typeof location === 'undefined') return ''
  try {
    const t = new URLSearchParams(location.search || '').get('token') || ''
    if (t) {
      try { sessionStorage.setItem('rt_web_token', t) } catch (e) { /* 隐私模式 */ }
      return t
    }
    try { return sessionStorage.getItem('rt_web_token') || '' } catch (e) { return '' }
  } catch (e) { return '' }
}

export function withLocalToken(url) {
  const t = localWebToken()
  if (!t) return url
  return url + (url.indexOf('?') >= 0 ? '&' : '?') + 'token=' + encodeURIComponent(t)
}

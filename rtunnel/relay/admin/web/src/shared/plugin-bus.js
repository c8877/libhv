// 插件数据通道：一条 WebSocket 承载所有卡片的数据订阅与一次性调用。
//
// 为什么不再逐卡定时 HTTP：
//   一个设备页十几张卡片、3–15 秒一轮，浏览器同时挂十几个请求，每次返回都把
//   表格整块换掉，滚动/输入都会被挤掉；relay 还要为每张卡片各走一次设备往返。
//   这里改为「订阅 + 服务端合并」：同一份 (plugin, op, params) 只采一次，多个
//   标签页/用户共享；内容没变时服务端只发 same:true，页面不重建表格。
//
// 约定：订阅以 cardKey 为单位，重复 subscribe 同一张卡片会替换旧参数（翻页、
// 排序、筛选都走这条路）。连接断开后自动重连并按最新参数重新订阅。
import { withRequestId } from './api.js'

const RECONNECT_MS = [1000, 2000, 5000, 10000]

class PluginBus {
  constructor(devid) {
    this.devid = devid
    this.ws = null
    this.ready = false
    this.closedByUs = false
    this.retry = 0
    this.seq = 0
    this.pending = new Map()      // rid -> {resolve, timer}
    this.subs = new Map()         // cardKey -> {plugin, op, params, every, onData, sent}
    this.openWaiters = []
    this.reconnectTimer = null
    this.paused = false
  }

  url() {
    const proto = location.protocol === 'https:' ? 'wss://' : 'ws://'
    return withRequestId(proto + location.host + '/ws/plugin-rpc/' + encodeURIComponent(this.devid))
  }

  ensure() {
    if (this.ws && (this.ws.readyState === 0 || this.ws.readyState === 1)) return
    if (this.ws && this.ws.readyState === 2) return   // 正在关闭，等 onclose 再重连
    let ws
    try {
      ws = new WebSocket(this.url())
    } catch (e) {
      this.scheduleReconnect()
      return
    }
    this.ws = ws
    ws.onopen = () => {
      this.ready = true
      this.retry = 0
      // 重连后按最新参数补订阅；期间的 data 推送已丢，这里会立刻重取一次
      for (const [key, s] of this.subs) {
        s.sent = ''
        if (!this.paused) this.sendSub(key, s)
      }
      const waiters = this.openWaiters
      this.openWaiters = []
      waiters.forEach((fn) => fn())
    }
    ws.onmessage = (ev) => this.onMessage(ev.data)
    ws.onclose = () => {
      const wasReady = this.ready
      this.ready = false
      this.ws = null
      for (const s of this.subs.values()) s.sent = ''
      if (wasReady) {
        for (const s of this.subs.values()) s.onData && s.onData({ t: 'conn', up: false })
      }
      for (const [, p] of this.pending) {
        clearTimeout(p.timer)
        p.resolve({ ok: false, error: '连接已断开' })
      }
      this.pending.clear()
      if (!this.closedByUs) this.scheduleReconnect()
    }
    ws.onerror = () => { /* onclose 会处理重连 */ }
  }

  scheduleReconnect() {
    if (this.closedByUs || this.reconnectTimer) return
    const ms = RECONNECT_MS[Math.min(this.retry, RECONNECT_MS.length - 1)]
    this.retry += 1
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null
      this.ensure()
    }, ms)
  }

  isReady() {
    return !!(this.ws && this.ws.readyState === 1 && this.ready)
  }

  hasSubs() {
    return this.subs.size > 0
  }

  // 页面切到后台时停掉服务端采集：没人看的时候不该让设备继续跑采集
  pauseAll() {
    this.paused = true
    if (!this.ready) return
    for (const key of this.subs.keys()) this.send({ t: 'unsub', id: key })
    for (const s of this.subs.values()) s.sent = ''
  }

  resumeAll() {
    this.paused = false
    if (!this.ready) return
    for (const [key, s] of this.subs) this.sendSub(key, s)
  }

  send(obj) {
    if (!this.ws || this.ws.readyState !== 1) return false
    this.ws.send(JSON.stringify(obj))
    return true
  }

  onMessage(raw) {
    let j
    try {
      j = JSON.parse(raw)
    } catch (e) {
      return
    }
    if (j.t === 'data') {
      const key = j.id
      const s = this.subs.get(key)
      if (s && s.onData) s.onData(j)
      return
    }
    if (j.t === 'result') {
      const p = this.pending.get(j.rid)
      if (!p) return
      this.pending.delete(j.rid)
      clearTimeout(p.timer)
      p.resolve(j)
    }
  }

  sendSub(key, s) {
    const sig = JSON.stringify([s.plugin, s.op, s.params, s.every])
    if (s.sent === sig) return
    const ok = this.send({ t: 'sub', id: key, plugin: s.plugin, op: s.op, params: s.params, every: s.every })
    if (ok) s.sent = sig
  }

  // 订阅一张卡片的数据。every=0 表示只取一次（静态信息卡片）。
  subscribe(key, spec, onData) {
    const s = {
      plugin: spec.plugin,
      op: spec.op,
      params: spec.params || {},
      every: Number(spec.every) || 0,
      onData,
      sent: '',
    }
    const old = this.subs.get(key)
    this.subs.set(key, s)
    if (!old && !this.ready) this.ensure()
    if (this.ready) {
      if (old && old.plugin === s.plugin && old.op === s.op &&
          JSON.stringify(old.params) === JSON.stringify(s.params) &&
          old.every === s.every) {
        s.sent = old.sent   // 参数没变：复用已有订阅，不重发
        return
      }
      if (old) this.send({ t: 'unsub', id: key })
      this.sendSub(key, s)
    }
  }

  unsubscribe(key) {
    if (!this.subs.has(key)) return
    this.subs.delete(key)
    if (this.ready) this.send({ t: 'unsub', id: key })
  }

  // 立即重取一次（手动刷新按钮）。订阅不存在时服务端会建一次性订阅。
  trigger(key) {
    const s = this.subs.get(key)
    if (s && this.ready) this.send({ t: 'trigger', id: key, plugin: s.plugin, op: s.op, params: s.params })
  }

  // 一次性调用（写操作、表单提交）。返回与 HTTP 相同的 {ok,data,error} 结构。
  call(plugin, op, params, write) {
    return new Promise((resolve) => {
      if (!this.ready) {
        // 连接还没建立：排队等握手完成，避免首屏操作直接失败
        this.openWaiters.push(() => resolve(this.call(plugin, op, params, write)))
        this.ensure()
        setTimeout(() => resolve({ ok: false, error: '数据通道未连接' }), 8000)
        return
      }
      const rid = 'r' + (++this.seq)
      // 与后台插件调用的等待上限对齐（插件 op timeout_ms 最大 300s + 2s），
      // 安装/更新 npm 包这类长操作不能在 60s 就被前端提前判超时。
      const timer = setTimeout(() => {
        this.pending.delete(rid)
        resolve({ ok: false, error: '设备响应超时' })
      }, 310000)
      this.pending.set(rid, { resolve, timer })
      this.send({ t: 'call', rid, plugin, op, params: params || {}, write: !!write })
    })
  }

  close() {
    this.closedByUs = true
    if (this.reconnectTimer) {
      clearTimeout(this.reconnectTimer)
      this.reconnectTimer = null
    }
    this.subs.clear()
    if (this.ws) this.ws.close()
    this.ws = null
  }
}

const buses = new Map()

// 每个设备页复用一条连接；页面卸载时 closeAll 释放
export function pluginBus(devid) {
  if (!devid) return null
  let b = buses.get(devid)
  if (!b) {
    b = new PluginBus(devid)
    buses.set(devid, b)
  }
  return b
}

export function closePluginBus(devid) {
  const b = buses.get(devid)
  if (!b) return
  b.close()
  buses.delete(devid)
}

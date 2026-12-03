// 管理接口连通性：api.js 每次请求上报结果，布局层用它显示「连接异常」横幅。
//
// 只按「连续失败」判断，不按单个接口：relay 或网络整体不可达时所有请求都会失败，
// 期间不会插入成功响应，所以 fails 会持续累加；某个接口单独 500 由页面自己的
// 失败提示负责，不在这里报「连接断开」。
import { reactive } from 'vue'

export const conn = reactive({
  okAt: 0,        // 最近一次收到响应的时刻（4xx 也算连通）
  failAt: 0,
  fails: 0,       // 连续失败次数，任何一次成功都会清零
  error: '',
  retrySeq: 0,    // 横幅点「重试」时自增，轮询器据此立即拉一次
})

export function reportOk() {
  conn.okAt = Date.now()
  conn.fails = 0
  conn.error = ''
}

export function reportFail(err) {
  conn.failAt = Date.now()
  conn.fails++
  conn.error = (err && err.message) || '请求失败'
}

// 横幅显示条件：连续两次失败，且之后没有成功；离线时直接显示
export function shouldShowBanner() {
  if (typeof navigator !== 'undefined' && navigator.onLine === false) return true
  return conn.fails >= 2 && conn.failAt > conn.okAt
}

export function retryNow() {
  conn.retrySeq++
}

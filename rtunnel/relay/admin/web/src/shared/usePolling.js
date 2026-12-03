// 统一轮询：页面可见才跑、离开页面停止、失败退避、401 停止。
//
// 用法：
//   const { error, lastOkMs, refresh } = usePolling(load, { interval: 5000 })
// task 抛错就记一次失败并指数退避（interval → 2x → 上限 backoffMax），
// 成功一次立刻回到正常间隔。横幅的「重试」会通过 conn.retrySeq 触发立即拉取。
import { onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { conn } from './conn.js'

export function usePolling(task, opts = {}) {
  const interval = Math.max(1000, Number(opts.interval) || 5000)
  const backoffMax = Math.max(interval, Number(opts.backoffMax) || 30000)
  const immediate = opts.immediate !== false
  const pauseHidden = opts.pauseHidden !== false

  const running = ref(false)
  const error = ref('')
  const lastOkMs = ref(0)

  let timer = 0
  let stopped = false
  let fails = 0
  let seq = 0
  let queued = false

  const delay = () => (fails ? Math.min(interval * Math.pow(2, fails - 1), backoffMax) : interval)

  function schedule() {
    clearTimeout(timer)
    if (stopped) return
    if (pauseHidden && document.hidden) return   // 恢复可见时由 onVisible 补一次
    timer = setTimeout(() => tick(), delay())
  }

  async function tick(manual) {
    if (stopped) return
    if (running.value) {
      // 手动刷新撞上正在跑的轮询：排队重跑一次，别让按钮白点
      if (manual) queued = true
      return
    }
    if (pauseHidden && document.hidden && !manual) return
    const mine = ++seq
    running.value = true
    try {
      await task()
      if (mine !== seq) return
      fails = 0
      error.value = ''
      lastOkMs.value = Date.now()
    } catch (e) {
      if (mine !== seq) return
      if (e && e.status === 401) {           // 会话过期，登录页接管，别继续打
        stopped = true
        clearTimeout(timer)
        return
      }
      fails++
      error.value = (e && e.message) || '请求失败'
    } finally {
      running.value = false
      if (mine === seq) {
        if (queued) {
          queued = false
          tick(true)
        } else {
          schedule()
        }
      }
    }
  }

  function onVisible() {
    if (document.hidden || stopped) return
    if (Date.now() - (lastOkMs.value || 0) > interval) tick()
    else schedule()
  }

  function stop() {
    stopped = true
    clearTimeout(timer)
  }

  function start() {
    stopped = false
    if (immediate) tick()
    else schedule()
  }

  const refresh = () => tick(true)

  watch(() => conn.retrySeq, () => { if (!stopped) tick(true) })

  onMounted(() => {
    document.addEventListener('visibilitychange', onVisible)
    start()
  })
  onBeforeUnmount(() => {
    stop()
    document.removeEventListener('visibilitychange', onVisible)
  })

  return { running, error, lastOkMs, refresh, start, stop }
}

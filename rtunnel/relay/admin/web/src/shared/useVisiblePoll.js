// 页面可见才轮询：挂载即拉一次，之后每隔 intervalMs 在页面可见时调用一次。
// 用法：useVisiblePoll(load) 或 useVisiblePoll(() => load(true), 5000)。
// 需要手动启停（对话框、任务完成即停、间隔可变）时传 { autoStart: false, immediate: false }，
// 然后使用返回的 start / stop / refresh。页面里不要再自己写 setInterval。
import { onBeforeUnmount, onMounted } from 'vue'

export function useVisiblePoll(load, intervalMs = 3000, opts = {}) {
  let timer = null
  let stopped = true
  let running = false
  const immediate = opts.immediate !== false
  const autoStart = opts.autoStart !== false
  const ms = () => {
    const v = typeof intervalMs === 'function' ? intervalMs() : intervalMs
    return Math.max(1000, Number(v) || 3000)
  }

  async function tick() {
    if (stopped || running) return
    if (document.hidden) return
    running = true
    try {
      await load()
    } catch (e) {
      // 轮询失败由 load 自己提示/保留上次数据，这里不打断定时器
    } finally {
      running = false
    }
  }

  function schedule() {
    if (timer) clearInterval(timer)
    timer = setInterval(() => { if (!document.hidden) tick() }, ms())
  }

  function start() {
    stopped = false
    if (immediate) tick()
    schedule()
  }

  function stop() {
    stopped = true
    if (timer) clearInterval(timer)
    timer = null
  }

  function refresh() {
    return tick()
  }

  onMounted(() => {
    if (autoStart) start()
  })
  onBeforeUnmount(stop)

  return { start, stop, refresh }
}

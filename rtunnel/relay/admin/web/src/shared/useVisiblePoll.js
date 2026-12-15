// 页面可见才轮询：挂载即拉一次，之后每 intervalMs 在页面可见时调用一次。
// 用法：useVisiblePoll(load) 或 useVisiblePoll(() => load(true), 5000)。
import { onBeforeUnmount, onMounted } from 'vue'

export function useVisiblePoll(load, intervalMs = 3000) {
  let timer = null
  onMounted(() => {
    load()
    timer = setInterval(() => {
      if (!document.hidden) load()
    }, intervalMs)
  })
  onBeforeUnmount(() => {
    if (timer) clearInterval(timer)
  })
}

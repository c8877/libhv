<template>
  <transition name="conn-slide">
    <div v-if="show" class="connbar" role="status" aria-live="polite">
      <el-icon class="ico"><WarningFilled /></el-icon>
      <span class="txt">
        <b>{{ online ? '与 relay 的连接异常' : '网络已断开' }}</b>
        <span class="detail">{{ detail }}</span>
      </span>
      <span v-if="conn.okAt" class="ago">最后成功 {{ agoText }}</span>
      <el-button size="small" :loading="pending" @click="retry">重试</el-button>
    </div>
  </transition>
</template>

<script setup>
// 全局连通性横幅：连续请求失败或断网时出现，成功后自动消失。
// 只反映「管理接口能不能通」，具体接口的业务错误仍由各页面就地提示。
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { ago } from '@/shared/utils.js'
import { conn, retryNow, shouldShowBanner } from '@/shared/conn.js'

const online = ref(typeof navigator === 'undefined' ? true : navigator.onLine !== false)
const now = ref(Date.now())
const pending = ref(false)

let timer = 0
function syncOnline() {
  online.value = navigator.onLine !== false
  // 断网时浏览器不会给请求失败之外的信号，直接让横幅立刻出现
  now.value = Date.now()
}

const show = computed(() => {
  now.value   // 让「最后成功」随时间变化时重新计算
  return shouldShowBanner() || !online.value
})

const detail = computed(() => {
  if (!online.value) return '请检查本机网络后重试，恢复后会自动刷新当前页面。'
  if (conn.error) return conn.error
  return '后台刷新已连续失败，页面数据可能不是最新的。'
})

const agoText = computed(() => {
  now.value
  const a = ago(conn.okAt)
  return a === '刚刚' ? a : a + ' 前'
})

async function retry() {
  pending.value = true
  retryNow()   // 正在轮询的页面会立即拉一次
  // 给请求留出时间，避免按钮一直转；真实结果由成功/失败自动清除横幅
  setTimeout(() => { pending.value = false }, 1200)
}

onMounted(() => {
  window.addEventListener('online', syncOnline)
  window.addEventListener('offline', syncOnline)
  timer = setInterval(() => { if (show.value) now.value = Date.now() }, 5000)
})
onBeforeUnmount(() => {
  window.removeEventListener('online', syncOnline)
  window.removeEventListener('offline', syncOnline)
  if (timer) clearInterval(timer)
})
</script>

<style scoped>
.connbar {
  display: flex;
  align-items: center;
  gap: 10px;
  flex: none;
  padding: 8px 24px;
  font-size: 13px;
  color: var(--el-color-warning-dark-2);
  background: var(--el-color-warning-light-9);
  border-bottom: 1px solid var(--el-color-warning-light-7);
}
.ico { flex: none; font-size: 16px; }
.txt { display: flex; align-items: baseline; gap: 8px; min-width: 0; flex: 1; }
.txt b { flex: none; font-weight: 600; }
.detail {
  color: var(--el-text-color-regular);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.ago { flex: none; color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums; }
.conn-slide-enter-active,
.conn-slide-leave-active { transition: opacity 0.2s ease, transform 0.2s ease; }
.conn-slide-enter-from,
.conn-slide-leave-to { opacity: 0; transform: translateY(-100%); }

@media (max-width: 720px) {
  .connbar { padding: 8px 14px; flex-wrap: wrap; align-items: flex-start; row-gap: 6px; }
  .ico { margin-top: 3px; }
  /* 标题/原因占满一行，时间与重试落到第二行，免得原因被挤成三行 */
  .txt { flex: 1 1 calc(100% - 26px); flex-direction: column; align-items: flex-start; gap: 2px; }
  .detail { white-space: normal; line-height: 1.45; }
  .ago { margin-left: 26px; }
  .connbar .el-button { margin-left: auto; }
}
</style>

// client 本地控制台：与管理台、设备本地页共用同一套 Vue 3 + Element Plus，
// 只通过本文件适配 rtunnel-client 的 /api/v1，最后内联成单个 HTML 嵌入客户端二进制。
import { createApp } from 'vue'
import 'element-plus/theme-chalk/dark/css-vars.css'
// ElMessage / ElMessageBox 是脚本调用，模板里没有对应组件，必须手动引入样式
import 'element-plus/es/components/message/style/css'
import 'element-plus/es/components/message-box/style/css'
import '@/style.css'
import './client.css'
import ClientApp from './ClientApp.vue'
import { readTokenFromQuery } from './api.js'

function applySystemTheme() {
  try {
    if (window.matchMedia && window.matchMedia('(prefers-color-scheme: dark)').matches) {
      document.documentElement.classList.add('dark')
    }
  } catch (e) { /* 忽略 */ }
}

readTokenFromQuery()
applySystemTheme()
document.title = 'rtunnel 客户端'
createApp(ClientApp).mount('#app')

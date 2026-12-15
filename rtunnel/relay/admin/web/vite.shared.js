// 三个 Vite 入口（管理台 / 设备本地页 / client 控制台）共用的 Vue + Element Plus 配置。
// 入口差异（outDir、input、base、分片策略）留在各自配置里。
import { fileURLToPath, URL } from 'node:url'
import vue from '@vitejs/plugin-vue'
import AutoImport from 'unplugin-auto-import/vite'
import Components from 'unplugin-vue-components/vite'
import { ElementPlusResolver } from 'unplugin-vue-components/resolvers'

export function vueElementPlugins() {
  return [
    vue(),
    AutoImport({
      resolvers: [ElementPlusResolver()],
      dts: false,
    }),
    Components({
      resolvers: [ElementPlusResolver()],
      dts: false,
    }),
  ]
}

export function srcAlias() {
  return { '@': fileURLToPath(new URL('./src', import.meta.url)) }
}

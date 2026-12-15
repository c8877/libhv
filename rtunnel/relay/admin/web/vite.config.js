import { fileURLToPath, URL } from 'node:url'
import { defineConfig } from 'vite'
import { srcAlias, vueElementPlugins } from './vite.shared.js'

export default defineConfig({
  plugins: vueElementPlugins(),
  resolve: {
    alias: srcAlias(),
  },
  // fs-ui.js 在 rtunnel/shared/web 下，与本地 Web 共用；dev 模式需要放行仓库目录
  server: {
    fs: {
      allow: [fileURLToPath(new URL('../../..', import.meta.url))],
    },
  },
  build: {
    chunkSizeWarningLimit: 2000,
  },
})

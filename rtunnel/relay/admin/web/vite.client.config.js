import { fileURLToPath, URL } from 'node:url'
import { defineConfig } from 'vite'
import { srcAlias, vueElementPlugins } from './vite.shared.js'

// client 本地控制台：与管理台、设备本地页共用 Vue 3 + Element Plus。
// 产物是单入口，最后会被 inline-client-page.mjs 内联成单个 HTML，
// 由 rtunnel-client 内置提供，不需要额外的静态资源目录。
export default defineConfig({
  plugins: vueElementPlugins(),
  resolve: {
    alias: srcAlias(),
  },
  base: './',
  build: {
    outDir: '../../../client/web/client-dist',
    emptyOutDir: true,
    assetsInlineLimit: 0,
    cssCodeSplit: false,
    rollupOptions: {
      input: { index: fileURLToPath(new URL('./client.html', import.meta.url)) },
      output: {
        inlineDynamicImports: true,
        entryFileNames: 'assets/client.js',
        chunkFileNames: 'assets/[name].js',
        assetFileNames: 'assets/[name][extname]',
      },
    },
  },
})

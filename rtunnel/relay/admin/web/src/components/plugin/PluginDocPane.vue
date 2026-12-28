<template>
  <div class="plugin-doc">
    <div class="doc-bar">
      <div class="toc">
        <a v-for="h in toc" :key="h.id" class="toc-item" @click="go(h.id)">{{ h.text }}</a>
      </div>
      <span class="spacer" />
      <el-button text size="small" @click="$router.push('/docs')">接口文档</el-button>
    </div>
    <div class="doc-body">
      <MarkdownView :source="source" @rendered="onRendered" />
    </div>
  </div>
</template>

<script setup>
// 插件开发文档与指南的渲染壳：正文唯一来源是仓库 docs/plugin-guide.md 与 docs/plugin-dev.md，
// 管理台只负责目录跳转与切换，不再复制一份 Markdown。
import { computed, ref, watch } from 'vue'
import { useRouter } from 'vue-router'
import MarkdownView from '@/components/MarkdownView.vue'
import guideDoc from '../../../../../../docs/plugin-guide.md?raw'
import devDoc from '../../../../../../docs/plugin-dev.md?raw'

const props = defineProps({
  kind: { type: String, default: 'guide' }, // guide | dev
})

const router = useRouter()
const toc = ref([])
const source = computed(() => (props.kind === 'dev' ? devDoc : guideDoc))

function onRendered(headings) {
  toc.value = (headings || []).filter((h) => h.level === 2)
}

function go(id) {
  const el = document.getElementById(id)
  if (el) el.scrollIntoView({ behavior: 'smooth', block: 'start' })
}


watch(() => props.kind, () => {
  toc.value = []
})
</script>

<style scoped>
.plugin-doc { max-width: 1120px; min-width: 0; }
.doc-bar {
  display: flex;
  align-items: flex-start;
  gap: 10px;
  flex-wrap: wrap;
  padding: 10px 12px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
  margin-bottom: 14px;
}
.toc { display: flex; flex-wrap: wrap; gap: 6px; flex: 1 1 320px; min-width: 0; }
.toc-item {
  font-size: 12.5px;
  line-height: 1.4;
  padding: 4px 10px;
  border: 1px solid var(--el-border-color);
  border-radius: 12px;
  background: var(--el-bg-color);
  cursor: pointer;
  white-space: nowrap;
  transition: border-color .15s, color .15s, background-color .15s;
}
.toc-item:hover { border-color: var(--el-color-primary); color: var(--el-color-primary); }
.doc-body { line-height: 1.75; min-width: 0; }
.doc-body :deep(.md-body) { max-width: none; }
@media (max-width: 599px) {
  .doc-bar { padding: 10px; gap: 8px; }
  .toc { flex-basis: 100%; }
  .doc-bar .spacer { display: none; }
  .toc-item { white-space: normal; }
}
</style>
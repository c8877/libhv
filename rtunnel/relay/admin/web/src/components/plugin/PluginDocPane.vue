<template>
  <div class="plugin-doc">
    <div class="doc-bar">
      <div class="toc">
        <a v-for="h in toc" :key="h.id" class="toc-item" @click="go(h.id)">{{ h.text }}</a>
      </div>
      <span class="spacer" />
      <el-button text size="small" @click="switchDoc">
        {{ kind === 'guide' ? '开发文档' : '开发指南' }}
      </el-button>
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

function switchDoc() {
  router.replace({ path: '/plugins', query: { ...router.currentRoute.value.query, view: props.kind === 'guide' ? 'dev' : 'guide' } })
}

watch(() => props.kind, () => {
  toc.value = []
})
</script>

<style scoped>
.plugin-doc { max-width: 1040px; }
.doc-bar {
  display: flex;
  align-items: flex-start;
  gap: 8px;
  flex-wrap: wrap;
  padding: 2px 0 10px;
  border-bottom: 1px solid var(--el-border-color-lighter);
  margin-bottom: 12px;
}
.toc { display: flex; flex-wrap: wrap; gap: 6px; flex: 1 1 320px; }
.toc-item {
  font-size: 12.5px;
  padding: 4px 9px;
  border: 1px solid var(--el-border-color);
  border-radius: 12px;
  cursor: pointer;
  white-space: nowrap;
}
.toc-item:hover { border-color: var(--el-color-primary); color: var(--el-color-primary); }
.doc-body { line-height: 1.75; }
@media (max-width: 599px) {
  .doc-bar { gap: 6px; }
  .toc { flex-basis: 100%; }
}
</style>

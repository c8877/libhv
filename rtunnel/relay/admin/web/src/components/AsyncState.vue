<template>
  <div v-if="error" class="as-box err" :class="{ compact }">
    <el-icon class="as-ico"><WarningFilled /></el-icon>
    <div class="as-body">
      <div class="as-t">{{ errorTitle }}</div>
      <div class="as-d">{{ error }}</div>
    </div>
    <el-button v-if="retryable" size="small" plain @click="$emit('retry')">重试</el-button>
  </div>

  <div v-else-if="loading" class="as-loading">
    <el-skeleton :rows="rows" animated />
  </div>

  <div v-else-if="empty" class="as-box" :class="{ compact }">
    <el-icon class="as-ico empty"><InfoFilled /></el-icon>
    <div class="as-body">
      <div class="as-t">{{ emptyText }}</div>
      <div v-if="emptyHint" class="as-d">{{ emptyHint }}</div>
    </div>
    <slot name="action" />
  </div>

  <slot v-else />
</template>

<script setup>
// 统一的「加载中 / 空 / 失败」三态：不再让每个卡片各写一套骨架、el-empty 和灰字。
// 用法：包住内容，只在三态都不成立时渲染默认插槽。
defineProps({
  loading: { type: Boolean, default: false },
  error: { type: String, default: '' },
  errorTitle: { type: String, default: '加载失败' },
  empty: { type: Boolean, default: false },
  emptyText: { type: String, default: '暂无数据' },
  emptyHint: { type: String, default: '' },
  rows: { type: Number, default: 3 },
  retryable: { type: Boolean, default: true },
  // 卡片内使用：减小上下留白，别把整张卡片撑高
  compact: { type: Boolean, default: false },
})
defineEmits(['retry'])
</script>

<style scoped>
.as-box {
  display: flex;
  align-items: center;
  gap: 10px;
  padding: 12px 4px;
}
.as-ico { flex: none; color: var(--el-color-warning); font-size: 17px; }
.as-ico.empty { color: var(--el-text-color-placeholder); font-size: 16px; }
.as-body { flex: 1; min-width: 0; line-height: 1.45; }
.as-t { font-size: 13px; color: var(--el-text-color-regular); }
.as-d { font-size: 12px; color: var(--el-text-color-secondary); word-break: break-word; }
.as-box.err .as-t { color: var(--el-color-warning); font-weight: 600; }
.as-loading { padding: 6px 4px; }
.as-box.compact { padding: 4px 2px; gap: 8px; }
.as-box.compact .as-t { font-size: 12.5px; }
</style>

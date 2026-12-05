<template>
  <AiChat bind-query />
</template>

<script setup>
// AI 助手全屏页（/assistant）：首页是仪表盘，助手不再占首页。
// 参考通用聊天页（居中对话 + 底部输入框）。
import AiChat from '@/components/AiChat.vue'
</script>

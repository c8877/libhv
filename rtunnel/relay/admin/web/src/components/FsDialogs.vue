<template>
  <FsEditorDialog :state="ui.editor" />
  <FsPreviewDialog :state="ui.preview" />
  <FsJsonDialog :state="ui.json" />
</template>

<script setup>
import FsEditorDialog from '@/components/FsEditorDialog.vue'
import FsPreviewDialog from '@/components/FsPreviewDialog.vue'
import FsJsonDialog from '@/components/FsJsonDialog.vue'

defineProps({
  ui: { type: Object, required: true },
})
</script>

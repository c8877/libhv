<template>
  <TtyManager
    :status="status"
    :devices="devices"
    @reload="reload"
    @open="$emit('open', $event)"
  />
</template>

<script setup>
import { onMounted, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import { api } from '../api.js'
import TtyManager from '../components/TtyManager.vue'

const props = defineProps({
  status: { type: Object, default: null },
})
const emit = defineEmits(['reload', 'open'])

const devices = ref([])

async function loadDevices() {
  try {
    const r = await api('devices')
    devices.value = r.items || []
  } catch (e) {
    devices.value = []
    ElMessage.error(e.message || '读取设备列表失败')
  }
}

function reload() {
  loadDevices()
  emit('reload')
}

// 刚连上 relay 时设备列表是异步拉的，连上后再补一次
watch(() => props.status && props.status.online, (on) => {
  if (on) loadDevices()
})

onMounted(loadDevices)
</script>

<template>
  <div class="grid-2">
    <div class="panel">
      <div class="panel-head"><h2>活动会话</h2><span class="muted">本地视角</span></div>
      <el-table :data="streams" size="small" class="w-full">
        <el-table-column prop="sid" label="SID" width="80" />
        <el-table-column label="类型" width="90">
          <template #default="{ row }">
            <el-tag disable-transitions size="small" effect="plain">{{ streamKind(row.kind) }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column prop="peer" label="对端" min-width="150" />
        <el-table-column prop="state" label="状态" width="100" />
        <el-table-column label="上行" width="100">
          <template #default="{ row }">{{ fmtBytes(row.up) }}</template>
        </el-table-column>
        <el-table-column label="下行" width="100">
          <template #default="{ row }">{{ fmtBytes(row.down) }}</template>
        </el-table-column>
        <template #empty>暂无会话</template>
      </el-table>
    </div>

    <div class="panel">
      <div class="panel-head"><h2>按需 agent</h2><span class="muted">--allow-shell</span></div>
      <el-table :data="children" size="small" class="w-full">
        <el-table-column prop="devid" label="设备" min-width="150" />
        <el-table-column prop="pid" label="PID" width="100" />
        <el-table-column label="" width="90" align="right">
          <template #default="{ row }">
            <el-button link type="danger" @click="stopChild(row)">停止</el-button>
          </template>
        </el-table-column>
        <template #empty>无</template>
      </el-table>
    </div>
  </div>
</template>

<script setup>
import { computed } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { api } from '../api.js'

const props = defineProps({
  status: { type: Object, default: null },
})
const emit = defineEmits(['reload'])

const streams = computed(() => (props.status && props.status.streams) || [])
const children = computed(() => (props.status && props.status.children) || [])

function fmtBytes(n) {
  n = Number(n) || 0
  if (n < 1024) return n + ' B'
  if (n < 1048576) return (n / 1024).toFixed(1) + ' KB'
  if (n < 1073741824) return (n / 1048576).toFixed(1) + ' MB'
  return (n / 1073741824).toFixed(2) + ' GB'
}

function streamKind(kind) {
  if (kind === 'tty') return '串口'
  if (kind === 'forward') return '映射'
  return 'SOCKS5'
}

async function stopChild(row) {
  try {
    await ElMessageBox.confirm('停止设备 ' + row.devid + ' 的按需 agent？', '停止按需 agent', {
      type: 'warning', confirmButtonText: '停止', cancelButtonText: '取消',
    })
  } catch (e) {
    return
  }
  try {
    await api('child', { method: 'POST', body: { devid: row.devid } })
    ElMessage.success('已发送停止信号')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '停止失败')
  }
}
</script>

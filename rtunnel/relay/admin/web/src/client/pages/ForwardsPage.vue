<template>
  <div class="page-stack">
    <div class="panel">
      <div class="panel-head">
        <h2>端口映射</h2>
        <span class="muted">本机监听 → 设备端口，最多 8 条</span>
      </div>
      <el-table :data="forwards" size="small" class="w-full">
        <el-table-column label="本机监听" min-width="170">
          <template #default="{ row }"><span class="mono">{{ row.listen }}</span></template>
        </el-table-column>
        <el-table-column label="设备" min-width="180">
          <template #default="{ row }">
            <el-button link type="primary" @click="$emit('open', row.devid)">{{ row.devid }}</el-button>
            <el-tag disable-transitions v-if="nameOf(row.devid)" size="small" effect="plain" class="tag-saved">{{ nameOf(row.devid) }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column label="目标端口" width="100">
          <template #default="{ row }">{{ row.target }}</template>
        </el-table-column>
        <el-table-column label="" width="90" align="right">
          <template #default="{ row }">
            <el-button link type="danger" @click="remove(row)">删除</el-button>
          </template>
        </el-table-column>
        <template #empty>暂无映射</template>
      </el-table>

      <el-form ref="formRef" :model="form" :rules="rules" label-position="top" class="add-form" @submit.prevent>
        <div class="form-row">
          <el-form-item label="设备" prop="devid" class="grow">
            <el-select
              v-model="form.devid"
              class="dev-pick"
              placeholder="选择在线设备，或直接输入设备 ID"
              filterable
              allow-create
              default-first-option
            >
              <el-option v-for="d in devices" :key="d.devid" :value="d.devid" :label="labelOf(d)" />
            </el-select>
          </el-form-item>
          <el-form-item label="目标端口" prop="target">
            <el-input-number v-model="form.target" class="w120" :min="1" :max="65535" :controls="false" />
          </el-form-item>
          <el-form-item label="本机监听地址" prop="host">
            <el-input v-model="form.host" class="mono w140" placeholder="127.0.0.1" />
          </el-form-item>
          <el-form-item label="本机端口" prop="localPort">
            <el-input-number v-model="form.localPort" class="w120" :min="1" :max="65535" :controls="false" />
          </el-form-item>
          <el-form-item class="form-act">
            <el-button type="primary" :loading="saving" @click="add">添加</el-button>
          </el-form-item>
        </div>
      </el-form>
      <div class="muted hint">端口必须是 agent <span class="mono">--allow</span> 列表里的端口，并且你的权限组也允许。</div>
    </div>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { api } from '../api.js'

const props = defineProps({
  status: { type: Object, default: null },
})
const emit = defineEmits(['reload', 'open'])

const formRef = ref(null)
const saving = ref(false)
const devices = ref([])
const form = reactive({ devid: '', target: 22, host: '127.0.0.1', localPort: 16022 })

const forwards = computed(() => (props.status && props.status.forwards) || [])
const devidRule = { pattern: /^[A-Za-z0-9._-]+$/, message: '只能包含字母、数字、点、下划线、短横线', trigger: 'blur' }
const rules = {
  host: [{ required: true, message: '请填写监听地址', trigger: 'blur' }],
  localPort: [{ required: true, message: '请填写监听端口', trigger: 'change' }],
  devid: [{ required: true, message: '请选择设备', trigger: 'change' }, devidRule],
  target: [{ required: true, message: '请填写目标端口', trigger: 'change' }],
}

function labelOf(d) {
  return d.name ? d.devid + ' · ' + d.name : d.devid
}

function nameOf(devid) {
  const d = devices.value.find((x) => x.devid === devid)
  return d ? d.name : ''
}

async function loadDevices() {
  try {
    const r = await api('devices')
    devices.value = (r.items || []).filter((d) => d.online)
  } catch (e) {
    devices.value = []
  }
}

async function add() {
  try {
    await formRef.value.validate()
  } catch (e) {
    return
  }
  saving.value = true
  try {
    await api('forward', {
      method: 'POST',
      body: { listen: form.host.trim() + ':' + form.localPort, devid: String(form.devid).trim(), port: form.target },
    })
    ElMessage.success('映射已添加')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '添加失败')
  } finally {
    saving.value = false
  }
}

async function remove(row) {
  try {
    await ElMessageBox.confirm('删除监听 ' + row.listen + ' 的映射？已建立的连接不会中断。', '删除映射', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch (e) {
    return
  }
  try {
    await api('forward', { method: 'POST', body: { action: 'del', port: row.port } })
    ElMessage.success('已删除映射')
    emit('reload')
  } catch (e) {
    ElMessage.error(e.message || '删除失败')
  }
}

onMounted(loadDevices)
</script>

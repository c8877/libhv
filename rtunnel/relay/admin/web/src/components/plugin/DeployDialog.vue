<template>
  <el-dialog v-model="open" title="部署到设备" :width="isPhone ? '94%' : '700px'"
             :close-on-click-modal="false">
    <el-form :model="form" label-width="96px" class="plg-form">
      <el-form-item label="插件">
        <span class="dd-plugin">{{ plugin?.name }}</span>
        <span class="mono muted dd-id">{{ plugin?.id }}</span>
      </el-form-item>
      <el-form-item label="版本">
        <el-select v-model="form.ver" class="w220">
          <el-option v-for="v in versions" :key="v.version + v.arch"
                     :label="v.version + ' · ' + v.arch" :value="v.version + '|' + v.arch" />
        </el-select>
        <span class="muted dd-hint">安装/升级用这个版本；其它动作可不带</span>
      </el-form-item>
      <el-form-item label="动作">
        <el-select v-model="form.action" class="w200">
          <el-option v-for="a in ACTIONS" :key="a.value" :label="a.label" :value="a.value" />
        </el-select>
        <span class="muted dd-hint">{{ actionHint }}</span>
      </el-form-item>
      <el-form-item label="设备" required>
        <el-select v-model="form.devids" multiple filterable collapse-tags collapse-tags-tooltip
                   class="w-full" placeholder="选择目标设备">
          <el-option v-for="d in devices" :key="d.devid"
                     :label="d.devid + (d.online ? '' : '（离线）')" :value="d.devid">
            <span>{{ d.devid }}</span>
            <el-tag size="small" :type="d.online ? 'success' : 'info'" class="dd-dev-tag">
              {{ d.online ? '在线' : '离线' }}
            </el-tag>
          </el-option>
        </el-select>
      </el-form-item>
    </el-form>
    <el-alert type="info" :closable="false" show-icon
              title="安装会先把包推到设备，再调用设备插件接口；加载/卸载/回滚直接下发指令。" />
    <template #footer>
      <el-button @click="open = false">取消</el-button>
      <el-button type="primary" :loading="saving" :disabled="!form.devids.length" @click="submit">
        创建作业（{{ form.devids.length }} 台）
      </el-button>
    </template>
  </el-dialog>
</template>

<script setup>
import { computed, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Api } from '@/shared/api.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { ACTIONS } from '@/shared/plugin-actions.js'

const emit = defineEmits(['created'])
const { isPhone } = useBreakpoint()

const open = ref(false)
const saving = ref(false)
const plugin = ref(null)
const versions = ref([])
const devices = ref([])
const form = reactive({ ver: '', action: 'install', devids: [] })

const actionHint = computed(() => {
  if (form.action === 'install') return '会推送包并安装到设备'
  if (form.action === 'delete_version' || form.action === 'activate') return '使用上方选择的版本'
  if (form.action === 'rollback') return '回滚到上一版或上方选择的版本'
  return '直接下发指令，不传文件'
})

async function loadDevices() {
  try {
    const [ag, dv] = await Promise.all([
      Api.get('/api/v1/agents').catch(() => []),
      Api.get('/api/v1/devices').catch(() => []),
    ])
    const by = new Map()
    for (const d of dv || []) by.set(d.devid, { devid: d.devid, online: false })
    for (const a of ag || []) by.set(a.devid, { devid: a.devid, online: true })
    devices.value = Array.from(by.values()).sort((a, b) => (a.devid < b.devid ? -1 : 1))
  } catch (e) {
    devices.value = []
  }
}

// 列表页与详情页共用：传插件对象进来，可选指定默认版本
function openWith(p, ver) {
  plugin.value = p
  versions.value = (p && p.versions) || []
  form.action = 'install'
  form.devids = []
  const target = ver || versions.value[0]
  form.ver = target ? target.version + '|' + target.arch : ''
  open.value = true
  if (!devices.value.length) loadDevices()
}

async function submit() {
  if (!plugin.value || !form.devids.length) return
  const [version, arch] = String(form.ver || '').split('|')
  saving.value = true
  try {
    const r = await Api.post('/api/v1/plugins/deploy', {
      action: form.action, id: plugin.value.id,
      version: version || '', arch: arch || '', devids: form.devids,
    })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '提交失败')
    const d = r.data || {}
    ElMessage.success(`已创建任务：${d.created || 0} 台` +
      ((d.skipped || []).length ? `，跳过 ${d.skipped.length}` : ''))
    open.value = false
    emit('created', { batchId: d.batch_id || '', plugin: plugin.value.id })
  } catch (e) {
    ElMessage.error('提交失败：' + (e.message || e))
  } finally {
    saving.value = false
  }
}

defineExpose({ openWith })
</script>

<style scoped>
.w220 { width: 220px; }
.w200 { width: 200px; }
.w-full { width: 100%; }
.dd-plugin { font-weight: 500; }
.dd-id { margin-left: 8px; font-size: 12px; }
.dd-hint { margin-left: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.dd-dev-tag { float: right; }
</style>

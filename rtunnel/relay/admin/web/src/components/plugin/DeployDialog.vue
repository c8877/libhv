<template>
  <el-dialog v-model="open" title="部署到设备" :width="isPhone ? '94%' : '680px'"
             :close-on-click-modal="false" class="dd-dialog">
    <div class="dd-target">
      <span class="dd-target-label">目标插件</span>
      <span class="dd-plugin">{{ plugin?.name }}</span>
      <span class="mono muted dd-id">{{ plugin?.id }}</span>
    </div>
    <el-form :model="form" label-position="top" class="plg-form dd-form">
      <div class="dd-grid">
        <el-form-item label="版本">
          <el-select v-model="form.ver" class="w-full">
            <el-option v-for="v in versions" :key="v.version + v.arch"
                       :label="v.version + ' · ' + v.arch" :value="v.version + '|' + v.arch" />
          </el-select>
          <span class="muted dd-hint">安装/升级用这个版本；其它动作可不带</span>
        </el-form-item>
        <el-form-item label="动作">
          <el-select v-model="form.action" class="w-full">
            <el-option v-for="a in ACTIONS" :key="a.value" :label="a.label" :value="a.value" />
          </el-select>
          <span class="muted dd-hint">{{ actionHint }}</span>
        </el-form-item>
      </div>
      <el-form-item v-if="groups.length" label="按分组">
        <el-select v-model="groupPick" clearable filterable class="w-full" :loading="groupBusy"
                   placeholder="选一个权限组，一次填入组内设备"
                   @change="pickGroup">
          <el-option v-for="g in groups" :key="g.id" :label="g.name" :value="g.id">
            <span>{{ g.name }}</span>
            <span class="muted dd-hint">
              {{ g.super || g.all_devices ? '全部设备' : (g.device_count || 0) + ' 台' }}
            </span>
          </el-option>
        </el-select>
        <span class="muted dd-hint">只填入当前账号能看到、并且组内的设备</span>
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
    <el-alert type="info" :closable="false" show-icon class="dd-note"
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
const groups = ref([])
const groupPick = ref(null)
const groupBusy = ref(false)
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
    for (const d of dv || []) by.set(d.devid, { devid: d.devid, online: d.online === true })
    // /api/v1/agents 里 online:false 的是断线设备的残留记录，别标成「在线」
    for (const a of ag || []) by.set(a.devid, { devid: a.devid, online: a.online !== false })
    devices.value = Array.from(by.values()).sort((a, b) => (a.devid < b.devid ? -1 : 1))
  } catch (e) {
    devices.value = []
  }
}

// 权限组就是"一组设备"。没有 group.read 的账号拉不到列表，这里直接不显示这一行，
// 逐台勾选照旧可用。
async function loadGroups() {
  try {
    const r = await Api.get('/api/v1/permission/groups')
    groups.value = Array.isArray(r) ? r : (r && r.items) || []
  } catch (e) {
    groups.value = []
  }
}

async function pickGroup(id) {
  if (!id) return
  groupBusy.value = true
  try {
    const g = await Api.get('/api/v1/permission/groups/' + id)
    const known = new Set(devices.value.map((d) => d.devid))
    // 超级组与「全部设备」组不落具体名单：直接取当前账号能看到的所有设备
    const hit = (g && (g.super || g.all_devices))
      ? Array.from(known)
      : ((g && g.devices) || []).filter((x) => known.has(x))
    if (!hit.length) {
      ElMessage.warning('该分组里没有当前账号可见的设备')
      return
    }
    form.devids = hit
    ElMessage.success(`已填入 ${hit.length} 台设备，可继续增删`)
  } catch (e) {
    ElMessage.error('读取分组失败：' + (e.message || e))
  } finally {
    groupBusy.value = false
  }
}

// 列表页、详情页与「设备版本对比」共用：传插件对象进来，可选指定版本与已选设备
function openWith(p, ver, devids) {
  plugin.value = p
  versions.value = (p && p.versions) || []
  form.action = 'install'
  form.devids = Array.isArray(devids) ? devids.slice() : []
  groupPick.value = null
  const target = ver || versions.value[0]
  form.ver = target ? target.version + '|' + target.arch : ''
  open.value = true
  if (!devices.value.length) loadDevices()
  // 分组每次打开都重取：刚建的组要能马上用来选设备，不能停留在上一轮的列表
  loadGroups()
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
.dd-target {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  padding: 9px 12px;
  margin-bottom: 14px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
}
.dd-target-label { font-size: 12px; color: var(--el-text-color-secondary); }
.dd-plugin { font-weight: 600; }
.dd-id { font-size: 12px; }
.dd-form :deep(.el-form-item) { margin-bottom: 14px; }
.dd-form :deep(.el-form-item__label) { padding-bottom: 4px; line-height: 1.4; }
.dd-form :deep(.el-select) { width: 100%; }
.dd-grid { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 0 14px; }
.dd-hint { display: block; margin-top: 3px; font-size: 12px; line-height: 1.45; color: var(--el-text-color-secondary); }
.dd-note { margin-top: 2px; }
.dd-dev-tag { float: right; }
@media (max-width: 599px) {
  .dd-grid { grid-template-columns: minmax(0, 1fr); }
}
</style>
<template>
  <div class="panel">
    <div class="panel-head">
      <h2>relay 升级</h2>
      <span class="spacer" />
      <el-button :loading="loading" @click="load">刷新</el-button>
    </div>

    <el-alert v-if="st.reason" type="warning" :closable="false" show-icon class="up-alert"
              :title="st.manageable ? '自更新暂不可用' : '当前布局不支持自更新'"
              :description="st.reason" />

    <el-descriptions :column="isPhone ? 1 : 2" size="small" border class="up-info">
      <el-descriptions-item label="当前版本">{{ st.version || '—' }}</el-descriptions-item>
      <el-descriptions-item label="架构">{{ st.arch || '—' }}</el-descriptions-item>
      <el-descriptions-item label="安装目录">{{ st.prefix || '—' }}</el-descriptions-item>
      <el-descriptions-item label="仓库最新版本">
        {{ st.latest || '无' }}
        <el-tag v-if="st.update_available" type="warning" size="small" class="up-tag">可更新</el-tag>
      </el-descriptions-item>
    </el-descriptions>

    <el-alert v-if="restarting" type="success" :closable="false" show-icon class="up-alert"
              :title="restartText" />

    <div class="hint muted">
      从本机文件仓库 <code>packages/relay/&lt;版本&gt;/&lt;架构&gt;/</code> 选择安装包，校验版本与架构后写入空闲的
      a/b 槽并切换 <code>rtunnel-relay</code> 软链，relay 退出后由 service 无条件拉起新版本。
      仓库里没有包时先到「部署」页上传。
    </div>

    <el-table :data="paged" v-loading="loading" row-key="version">
      <el-table-column prop="version" label="版本" width="140">
        <template #default="{ row }">
          <span>{{ row.version }}</span>
          <el-tag v-if="row.current" type="success" size="small" class="up-tag">当前</el-tag>
          <el-tag v-else-if="row.latest" type="info" size="small" class="up-tag">最新</el-tag>
        </template>
      </el-table-column>
      <el-table-column prop="arch" label="架构" width="100" />
      <el-table-column prop="name" label="文件" min-width="240" />
      <el-table-column label="大小" width="100">
        <template #default="{ row }">{{ bytes(row.size, true) }}</template>
      </el-table-column>
      <el-table-column label="时间" width="170">
        <template #default="{ row }">{{ time(row.mtime_ms) }}</template>
      </el-table-column>
      <el-table-column label="操作" width="150" fixed="right">
        <template #default="{ row }">
          <el-button link type="primary" size="small" :loading="applying === row.version"
                     :disabled="!!applying || !st.manageable" @click="install(row)">
            {{ row.current ? '重装' : (row.newer ? '升级' : '降级') }}
          </el-button>
        </template>
      </el-table-column>
      <template #empty>
        <el-empty description="文件仓库里没有适用本机架构的 relay 安装包" :image-size="70">
          <el-button @click="$router.push('/deploy')">去部署页上传</el-button>
        </el-empty>
      </template>
    </el-table>

    <div v-if="packages.length > per" class="list-pager">
      <el-pagination v-model:current-page="page" :page-size="per" :total="packages.length"
                     layout="prev, pager, next, total" background />
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { usePaged } from '@/shared/usePaged.js'
import { relayUpdate } from '@/shared/store.js'
import { bytes, time } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'

const { isPhone } = useBreakpoint()
const st = reactive({ version: '', arch: '', prefix: '', packages: [], manageable: false, reason: '' })
const loading = ref(false)
const packages = computed(() => st.packages || [])
const { page, per, rows: paged } = usePaged(packages, { per: 20 })
const applying = ref('')
const restarting = ref(false)
const restartText = ref('')
let stopped = false

async function load() {
  loading.value = true
  try {
    const r = await Api.get('/api/v1/relay/self-update')
    Object.assign(st, r || {})
    relayUpdate.data = r || null
  } catch (e) {
    ElMessage.error(e.message || '读取版本信息失败')
  } finally {
    loading.value = false
  }
}

async function waitRestart(version) {
  restarting.value = true
  restartText.value = `已安装 relay ${version}，正在重启并等待恢复…`
  // 给旧进程一点时间完成 drain 并退出后再探活
  await new Promise((r) => setTimeout(r, 1500))
  for (let i = 0; i < 40 && !stopped; i++) {
    try {
      const ov = await Api.get('/api/v1/overview')
      if (ov && ov.version) {
        restartText.value = `relay 已恢复（版本 ${ov.version}），正在刷新页面…`
        await new Promise((r) => setTimeout(r, 400))
        location.reload()
        return
      }
    } catch (e) { /* 重启期间连接断开属正常 */ }
    await new Promise((r) => setTimeout(r, 1000))
  }
  if (!stopped) {
    restartText.value = '等待 relay 重启超时，请检查服务状态后手动刷新页面'
    applying.value = ''
  }
}

async function install(row) {
  const action = row.current ? '重装当前版本' : (row.newer ? '升级到' : '降级到')
  const force = !row.newer
  try {
    await ElMessageBox.confirm(
      `将${action} relay ${row.version} 并自动重启服务，期间管理台和隧道会短暂断开。确定继续？`,
      '更新 relay', { type: 'warning' })
  } catch (e) {
    return
  }
  applying.value = row.version
  try {
    const r = await Api.post('/api/v1/relay/self-update', { version: row.version, force })
    ElMessage.success((r && r.message) || '已安装，正在重启')
    await waitRestart(row.version)
  } catch (e) {
    applying.value = ''
    ElMessage.error(e.message || '更新失败')
  }
}

onMounted(load)
onBeforeUnmount(() => { stopped = true })
</script>

<style scoped>
.up-alert { margin-bottom: 12px; }
.up-info { margin-bottom: 12px; }
.up-tag { margin-left: 6px; }
</style>

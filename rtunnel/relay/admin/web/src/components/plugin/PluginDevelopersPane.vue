<template>
  <div class="dev-pane">
    <el-form inline size="small" class="dev-bar" @submit.prevent>
      <el-form-item>
        <el-input v-model="q" placeholder="搜索 devkey / 名称" clearable class="dev-q"
                  @keyup.enter="onSearch" @clear="onSearch">
          <template #prefix><el-icon><Search /></el-icon></template>
        </el-input>
      </el-form-item>
      <el-form-item>
        <el-button :loading="loading" @click="load">刷新</el-button>
      </el-form-item>
      <el-form-item class="dev-bar-add">
        <el-button v-if="canManage" type="primary" @click="openCreate">新建开发者</el-button>
      </el-form-item>
      <el-form-item class="dev-bar-total">
        <span class="muted small">共 {{ total }} 个开发者</span>
      </el-form-item>
    </el-form>

    <AsyncState v-if="!loading && !rows.length" :empty="true" empty-text="还没有开发者" />
    <template v-else>
      <el-table :data="rows" v-loading="loading" size="small" class="dev-table" row-key="id">
        <el-table-column label="开发者" :min-width="isPhone ? 0 : 200">
          <template #default="{ row }">
            <div class="dev-name">
              <el-link type="primary" :underline="false" @click="openDetail(row)">{{ row.name || row.devkey }}</el-link>
              <el-tag v-if="row.verified" size="small" type="success" effect="plain">已认证</el-tag>
              <el-tag v-if="row.status === 'suspended'" size="small" type="danger" effect="plain">已停用</el-tag>
              <el-tag v-if="row.devkey === 'official'" size="small" effect="plain">官方</el-tag>
            </div>
            <div class="muted small mono">{{ row.devkey }}</div>
            <div v-if="isPhone" class="dev-cell-sub">
              <div class="muted">{{ row.bio || '—' }}</div>
              <div class="muted">插件 {{ row.plugin_count || 0 }} · {{ fmtTime(row.created_ms) }}</div>
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="简介" min-width="200" show-overflow-tooltip>
          <template #default="{ row }">{{ row.bio || '—' }}</template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="插件数" width="80">
          <template #default="{ row }">{{ row.plugin_count || 0 }}</template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="创建时间" width="150">
          <template #default="{ row }">{{ fmtTime(row.created_ms) }}</template>
        </el-table-column>
        <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 76 : 130" fixed="right">
          <template #default="{ row }">
            <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onAction(c, row)">
              <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
              <template #dropdown>
                <el-dropdown-menu>
                  <el-dropdown-item command="detail">详情</el-dropdown-item>
                  <el-dropdown-item v-if="canEdit(row)" command="edit">编辑…</el-dropdown-item>
                </el-dropdown-menu>
              </template>
            </el-dropdown>
            <template v-else>
              <el-button link type="primary" size="small" @click="openDetail(row)">详情</el-button>
              <el-button v-if="canEdit(row)" link type="primary" size="small" @click="openDetail(row, 'info')">编辑…</el-button>
            </template>
          </template>
        </el-table-column>
        <template #empty><el-empty description="还没有开发者" :image-size="54" /></template>
      </el-table>

      <div class="list-pager">
        <el-pagination v-model:current-page="page" :page-size="per" :total="total"
                       layout="prev, pager, next, total" background @current-change="load" />
      </div>
    </template>

    <!-- 新建开发者 -->
    <el-dialog v-model="cr.open" title="新建开发者" :width="isPhone ? '94%' : '560px'" :close-on-click-modal="false" class="dev-dialog">
      <el-form ref="crFormRef" :model="cr.form" :rules="crRules" label-position="top" size="small" class="dev-dlg-form">
        <el-form-item label="devkey" prop="devkey">
          <el-input v-model="cr.form.devkey" placeholder="2-24 位小写字母开头，可含数字和 -" />
        </el-form-item>
        <el-form-item label="名称" prop="name">
          <el-input v-model="cr.form.name" placeholder="显示名称" />
        </el-form-item>
        <el-form-item label="简介">
          <el-input v-model="cr.form.bio" type="textarea" :rows="2" placeholder="一句话介绍" />
        </el-form-item>
        <el-form-item label="主页" prop="homepage">
          <el-input v-model="cr.form.homepage" placeholder="https://example.com（可选）" />
        </el-form-item>
        <el-form-item label="联系方式">
          <el-input v-model="cr.form.contact" placeholder="邮箱或群号（可选）" />
        </el-form-item>
        <el-form-item label="负责人">
          <el-select v-model="cr.form.owner_user_id" filterable clearable placeholder="默认当前账号" class="w-full">
            <el-option v-for="u in users" :key="u.id" :label="u.username + ' (#' + u.id + ')'" :value="u.id" />
          </el-select>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="cr.open = false">取消</el-button>
        <el-button type="primary" :loading="cr.saving" @click="submitCreate">创建</el-button>
      </template>
    </el-dialog>

    <!-- 开发者详情抽屉 -->
    <el-drawer v-model="dt.open" :size="isPhone ? '100%' : '760px'" destroy-on-close class="dev-drawer">
      <template #header>
        <div class="dev-drawer-head">
          <span class="dev-drawer-title">{{ dtTitle }}</span>
          <span v-if="dt.dev" class="muted small">开发者资料、成员与发布令牌</span>
        </div>
      </template>
      <div v-if="dt.loading && !dt.dev" class="muted">读取中…</div>
      <template v-else-if="dt.dev">
        <el-tabs v-model="dt.tab" class="dev-tabs">
          <el-tab-pane label="基本信息" name="info">
            <el-descriptions :column="1" border size="small" class="dev-desc">
              <el-descriptions-item label="devkey"><span class="mono">{{ dt.dev.devkey }}</span></el-descriptions-item>
              <el-descriptions-item label="状态">
                <el-tag size="small" :type="dt.dev.status === 'active' ? 'success' : 'danger'">
                  {{ dt.dev.status === 'active' ? '正常' : '已停用' }}
                </el-tag>
                <el-tag v-if="dt.dev.verified" size="small" type="success" effect="plain" class="dev-ml">已认证</el-tag>
                <el-tag v-if="dt.dev.auto_publish" size="small" effect="plain" class="dev-ml">自动发布</el-tag>
              </el-descriptions-item>
              <el-descriptions-item label="负责人账号 ID">{{ dt.dev.owner_user_id || '—' }}</el-descriptions-item>
              <el-descriptions-item label="创建时间">{{ fmtTime(dt.dev.created_ms) }}</el-descriptions-item>
              <el-descriptions-item label="更新时间">{{ fmtTime(dt.dev.updated_ms) }}</el-descriptions-item>
            </el-descriptions>
            <el-form ref="edFormRef" :model="ed" :rules="edRules" label-position="top" size="small" class="dev-form">
              <el-form-item label="名称" prop="name">
                <el-input v-model="ed.name" />
              </el-form-item>
              <el-form-item label="简介">
                <el-input v-model="ed.bio" type="textarea" :rows="2" />
              </el-form-item>
              <el-form-item label="主页" prop="homepage">
                <el-input v-model="ed.homepage" placeholder="https://..." />
              </el-form-item>
              <el-form-item label="联系方式">
                <el-input v-model="ed.contact" />
              </el-form-item>
              <template v-if="canManage">
                <el-form-item label="已认证" class="dev-switch-item">
                  <el-switch v-model="ed.verified" />
                  <span class="muted dev-hint">认证开发者显示徽标</span>
                </el-form-item>
                <el-form-item label="自动发布" class="dev-switch-item">
                  <el-switch v-model="ed.auto_publish" />
                  <span class="muted dev-hint">审核模式 trusted 时可信开发者直接发布</span>
                </el-form-item>
                <el-form-item label="状态" class="dev-switch-item">
                  <el-radio-group v-model="ed.status">
                    <el-radio value="active">正常</el-radio>
                    <el-radio value="suspended">停用</el-radio>
                  </el-radio-group>
                </el-form-item>
              </template>
              <el-form-item class="dev-form-actions">
                <el-button type="primary" :loading="ed.saving" :disabled="!canEdit(dt.dev)" @click="saveEdit">保存</el-button>
              </el-form-item>
            </el-form>
          </el-tab-pane>

          <el-tab-pane :label="'成员 (' + (dt.dev.members || []).length + ')'" name="members">
            <el-alert v-if="!canEdit(dt.dev)" type="info" :closable="false" show-icon class="dev-alert"
                      title="只有开发者 owner 或平台管理员可以管理成员" />
            <el-form v-if="canEdit(dt.dev)" inline size="small" class="dev-add" @submit.prevent>
              <el-form-item>
                <el-select v-model="mb.user_id" filterable placeholder="选择账号" class="w200">
                  <el-option v-for="u in users" :key="u.id" :label="u.username + ' (#' + u.id + ')'" :value="u.id" />
                </el-select>
              </el-form-item>
              <el-form-item>
                <el-select v-model="mb.role" class="w110">
                  <el-option label="成员" value="member" />
                  <el-option label="所有者" value="owner" />
                </el-select>
              </el-form-item>
              <el-form-item>
                <el-button type="primary" :loading="mb.busy" :disabled="!mb.user_id" @click="addMember">添加成员</el-button>
              </el-form-item>
            </el-form>
            <el-table :data="dt.dev.members || []" size="small" class="dev-table">
              <el-table-column label="账号" min-width="140">
                <template #default="{ row }">
                  <span>{{ row.username || '#' + row.user_id }}</span>
                  <span class="muted small"> #{{ row.user_id }}</span>
                </template>
              </el-table-column>
              <el-table-column label="角色" width="100">
                <template #default="{ row }">
                  <el-tag size="small" effect="plain" :type="row.role === 'owner' ? 'warning' : 'info'">
                    {{ row.role === 'owner' ? '所有者' : '成员' }}
                  </el-tag>
                </template>
              </el-table-column>
              <el-table-column label="操作" width="90">
                <template #default="{ row }">
                  <el-button link type="danger" size="small" :disabled="!canEdit(dt.dev)"
                             @click="removeMember(row)">移除</el-button>
                </template>
              </el-table-column>
              <template #empty><el-empty description="还没有成员" :image-size="54" /></template>
            </el-table>
          </el-tab-pane>

          <el-tab-pane label="发布令牌" name="tokens">
            <el-alert v-if="!canEdit(dt.dev)" type="info" :closable="false" show-icon class="dev-alert"
                      title="只有开发者 owner 或平台管理员可以创建发布令牌" />
            <template v-else>
              <el-form inline size="small" class="dev-add" @submit.prevent>
                <el-form-item>
                  <el-select v-model="tk.user_id" clearable placeholder="默认当前账号" class="w180">
                    <el-option v-for="m in (dt.dev.members || [])" :key="m.user_id"
                               :label="(m.username || '#' + m.user_id) + ' (' + m.role + ')'" :value="m.user_id" />
                  </el-select>
                </el-form-item>
                <el-form-item>
                  <el-input v-model="tk.name" placeholder="令牌名称" class="w160" />
                </el-form-item>
                <el-form-item>
                  <el-input-number v-model="tk.expires_in_days" :min="0" :max="3650" controls-position="right"
                                   class="w130" />
                  <span class="muted dev-hint">天（0=不过期）</span>
                </el-form-item>
                <el-form-item>
                  <el-button type="primary" :loading="tk.busy" @click="createToken">生成发布令牌</el-button>
                </el-form-item>
              </el-form>
              <el-alert v-if="tk.plain" type="success" :closable="false" show-icon class="dev-alert"
                        title="发布令牌已生成，只显示这一次，请立即复制保存">
                <div class="dev-token-row">
                  <code class="mono dev-token">{{ tk.plain }}</code>
                  <el-button link type="primary" size="small" @click="copyText(tk.plain, '已复制令牌')">复制</el-button>
                </div>
                <div class="muted small">
                  用法：把令牌写入 0600 文件（如 ~/.rtunnel-plugin-atk），然后
                  <code class="mono">rtunnel-client plugin publish --atk-file &lt;文件&gt; --developer {{ dt.dev.devkey }}</code>
                </div>
              </el-alert>
              <el-descriptions v-if="tk.last" :column="1" border size="small" class="dev-desc">
                <el-descriptions-item label="最近生成">
                  {{ tk.last.name }} · 前缀 <span class="mono">{{ tk.last.token_prefix }}</span>
                  · 账号 {{ tk.last.username }}
                  · 过期 {{ tk.last.expires_at_ms ? fmtTime(tk.last.expires_at_ms) : '永不过期' }}
                </el-descriptions-item>
              </el-descriptions>
              <div class="muted small dev-tip">
                发布令牌只继承所属账号权限（plugin.read / plugin.publish），不能管理令牌、不能审核、不能评分评论。
              </div>
            </template>
          </el-tab-pane>

          <el-tab-pane :label="'插件 (' + (dt.dev.plugins || []).length + ')'" name="plugins">
            <el-table :data="dt.dev.plugins || []" size="small" class="dev-table">
              <el-table-column label="插件" min-width="160">
                <template #default="{ row }">
                  <el-link type="primary" :underline="false" @click="$emit('detail', row)">
                    {{ row.kind }}/{{ row.id }}
                  </el-link>
                </template>
              </el-table-column>
              <el-table-column label="状态" width="100">
                <template #default="{ row }">
                  <el-tag size="small" :type="stateType(row.state)">{{ stateLabel(row.state) }}</el-tag>
                </template>
              </el-table-column>
              <el-table-column label="最新版本" width="110">
                <template #default="{ row }"><span class="mono">{{ row.latest_version || '—' }}</span></template>
              </el-table-column>
              <el-table-column label="下载" width="80">
                <template #default="{ row }">{{ row.download_count || 0 }}</template>
              </el-table-column>
              <el-table-column label="评分" width="140">
                <template #default="{ row }">
                  <el-rate :model-value="Number(row.rating_avg || 0)" disabled allow-half size="small" />
                  <span class="muted small">{{ Number(row.rating_avg || 0).toFixed(1) }} ({{ row.rating_count || 0 }})</span>
                </template>
              </el-table-column>
              <template #empty><el-empty description="还没有插件" :image-size="54" /></template>
            </el-table>
          </el-tab-pane>
        </el-tabs>
      </template>
    </el-drawer>
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Search, ArrowDown } from '@element-plus/icons-vue'
import { Api } from '@/shared/api.js'
import { auth, can } from '@/shared/store.js'
import { timeShort as fmtTime, copyText } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import AsyncState from '@/components/AsyncState.vue'

const emit = defineEmits(['detail'])
const { isPhone } = useBreakpoint()
const canManage = computed(() => can('plugin.developer') || can('plugin.write'))
const myId = computed(() => (auth.me && auth.me.id) || 0)

const rows = ref([])
const total = ref(0)
const page = ref(1)
const per = 20
const loading = ref(false)
const q = ref('')
const users = ref([])
let seq = 0

function stateLabel(s) {
  return { pending: '待审核', rejected: '已驳回', published: '已发布', unlisted: '已下架',
    deprecated: '已废弃' }[s] || s
}
function stateType(s) {
  if (s === 'pending') return 'warning'
  if (s === 'rejected') return 'danger'
  if (s === 'unlisted' || s === 'deprecated') return 'info'
  return 'success'
}
function canEdit(dev) {
  if (!dev) return false
  return canManage.value || dev.owner_user_id === myId.value
}

async function loadUsers() {
  if (users.value.length) return
  try {
    const r = await Api.get('/api/v1/users')
    const arr = Array.isArray(r) ? r : (r && Array.isArray(r.items) ? r.items : [])
    users.value = arr.map((u) => ({ id: u.id, username: u.username || ('#' + u.id) }))
  } catch (e) {
    users.value = []
  }
}

async function load() {
  const my = ++seq
  loading.value = true
  try {
    const p = new URLSearchParams()
    p.set('page', String(page.value))
    p.set('page_size', String(per))
    if (q.value.trim()) p.set('q', q.value.trim())
    const r = await Api.get('/api/v1/plugin-developers?' + p.toString())
    if (my !== seq) return
    rows.value = (r && r.items) || []
    total.value = (r && r.total) || rows.value.length
  } catch (e) {
    if (my === seq) {
      rows.value = []
      total.value = 0
    }
  } finally {
    if (my === seq) loading.value = false
  }
}
function onSearch() {
  page.value = 1
  load()
}

// ---- 新建开发者 ----
const cr = reactive({
  open: false, saving: false,
  form: { devkey: '', name: '', bio: '', contact: '', homepage: '', owner_user_id: 0 },
})
const crFormRef = ref(null)
const urlRule = (rule, value, cb) => {
  if (!value) return cb()
  if (/^https?:\/\/.+/i.test(String(value).trim())) return cb()
  cb(new Error('只允许 http:// 或 https:// 链接'))
}
const crRules = {
  devkey: [
    { required: true, message: 'devkey 不能为空', trigger: 'blur' },
    { pattern: /^[a-z][a-z0-9-]{1,23}$/, message: '2-24 位小写字母开头，可含数字和 -', trigger: 'blur' },
  ],
  name: [{ required: true, message: '名称不能为空', trigger: 'blur' }],
  homepage: [{ validator: urlRule, trigger: 'blur' }],
}
function openCreate() {
  cr.form = { devkey: '', name: '', bio: '', contact: '', homepage: '', owner_user_id: 0 }
  cr.open = true
  loadUsers()
}
async function submitCreate() {
  if (!crFormRef.value) return
  try {
    await crFormRef.value.validate()
  } catch (e) {
    return
  }
  cr.saving = true
  try {
    const body = { ...cr.form }
    if (!body.owner_user_id) delete body.owner_user_id
    const r = await Api.post('/api/v1/plugin-developers', body)
    if (r && r.ok === false) throw new Error(r.error || '创建失败')
    ElMessage.success('已创建开发者 ' + cr.form.devkey)
    cr.open = false
    await load()
  } catch (e) {
    ElMessage.error('创建失败：' + (e.message || e))
  } finally {
    cr.saving = false
  }
}

// ---- 详情抽屉 ----
const dt = reactive({ open: false, loading: false, tab: 'info', dev: null })
const dtTitle = computed(() => {
  const d = dt.dev
  return d ? (d.name || d.devkey) + ' (' + d.devkey + ')' : '开发者'
})
const ed = reactive({ saving: false, name: '', bio: '', contact: '', homepage: '', verified: false, auto_publish: false, status: 'active' })
const edFormRef = ref(null)
const edRules = {
  name: [{ required: true, message: '名称不能为空', trigger: 'blur' }],
  homepage: [{ validator: urlRule, trigger: 'blur' }],
}

function fillEdit(d) {
  ed.name = d.name || ''
  ed.bio = d.bio || ''
  ed.contact = d.contact || ''
  ed.homepage = d.homepage || ''
  ed.verified = !!d.verified
  ed.auto_publish = !!d.auto_publish
  ed.status = d.status || 'active'
}

async function loadDetail(id) {
  dt.loading = true
  try {
    const d = await Api.get('/api/v1/plugin-developers/' + id)
    dt.dev = d
    fillEdit(d || {})
  } catch (e) {
    ElMessage.error('读取开发者失败：' + (e.message || e))
    dt.open = false
  } finally {
    dt.loading = false
  }
}

async function openDetail(row, tab) {
  dt.dev = null
  dt.tab = tab || 'info'
  dt.open = true
  tk.plain = ''
  tk.last = null
  loadUsers()
  await loadDetail(row.id)
}

async function saveEdit() {
  if (!dt.dev) return
  if (!edFormRef.value) return
  try {
    await edFormRef.value.validate()
  } catch (e) {
    return
  }
  ed.saving = true
  try {
    const body = { name: ed.name.trim(), bio: ed.bio, contact: ed.contact, homepage: ed.homepage.trim() }
    if (canManage.value) {
      body.verified = !!ed.verified
      body.auto_publish = !!ed.auto_publish
      body.status = ed.status
    }
    await Api.patch('/api/v1/plugin-developers/' + dt.dev.id, body)
    ElMessage.success('已保存')
    await loadDetail(dt.dev.id)
    await load()
  } catch (e) {
    ElMessage.error('保存失败：' + (e.message || e))
  } finally {
    ed.saving = false
  }
}

// ---- 成员 ----
const mb = reactive({ user_id: 0, role: 'member', busy: false })
async function addMember() {
  if (!dt.dev || !mb.user_id) return
  mb.busy = true
  try {
    const r = await Api.post('/api/v1/plugin-developers/' + dt.dev.id + '/members',
      { user_id: mb.user_id, role: mb.role })
    if (r && r.ok === false) throw new Error(r.error || '添加失败')
    ElMessage.success('已添加成员')
    mb.user_id = 0
    mb.role = 'member'
    await loadDetail(dt.dev.id)
  } catch (e) {
    ElMessage.error('添加失败：' + (e.message || e))
  } finally {
    mb.busy = false
  }
}
async function removeMember(row) {
  if (!dt.dev) return
  try {
    await ElMessageBox.confirm('把 ' + (row.username || '#' + row.user_id) + ' 从该开发者移除？',
      '移除成员', { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.del('/api/v1/plugin-developers/' + dt.dev.id + '/members/' + row.user_id)
    ElMessage.success('已移除')
    await loadDetail(dt.dev.id)
  } catch (e) {
    ElMessage.error('移除失败：' + (e.message || e))
  }
}

// ---- 发布令牌 ----
const tk = reactive({ user_id: 0, name: 'plugin-publish', expires_in_days: 0, busy: false, plain: '', last: null })
async function createToken() {
  if (!dt.dev) return
  tk.busy = true
  try {
    const body = { name: tk.name || 'plugin-publish' }
    if (tk.user_id) body.user_id = tk.user_id
    if (tk.expires_in_days > 0) body.expires_in_days = tk.expires_in_days
    const r = await Api.post('/api/v1/plugin-developers/' + dt.dev.id + '/tokens', body)
    const token = (r && (r.token || (r.data && r.data.token))) || ''
    if (!token) throw new Error((r && r.error) || '没有返回令牌')
    tk.plain = token
    tk.last = r
    ElMessage.success('已生成发布令牌')
  } catch (e) {
    ElMessage.error('生成失败：' + (e.message || e))
  } finally {
    tk.busy = false
  }
}

function onAction(cmd, row) {
  if (cmd === 'detail') openDetail(row)
  else if (cmd === 'edit') openDetail(row, 'info')
}

onMounted(() => {
  load()
  loadUsers()
})

defineExpose({ reload: load })
</script>

<style scoped>
.dev-pane { min-width: 0; }
.dev-bar {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  margin-bottom: 10px;
  padding: 10px 12px 2px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
}
.dev-bar :deep(.el-form-item) { margin-bottom: 8px; margin-right: 0; }
.dev-bar-add { margin-left: auto; }
.dev-bar-total { margin-left: 4px; }
.dev-q { width: 260px; }
.dev-table { width: 100%; }
.dev-table :deep(.el-table__inner-wrapper) { overflow-x: auto; }
.dev-table :deep(.el-table__body-wrapper) { overflow-x: visible; }
.dev-name { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; font-weight: 500; }
.dev-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 2px; font-size: 12px; }
.dev-desc { margin-bottom: 14px; }
.dev-ml { margin-left: 6px; }
.dev-drawer-head { display: flex; flex-direction: column; gap: 2px; min-width: 0; }
.dev-drawer-title { font-size: 16px; font-weight: 600; line-height: 1.35; word-break: break-word; }
.dev-tabs :deep(.el-tabs__header) { margin-bottom: 14px; }
.dev-form {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 0 16px;
  max-width: none;
}
.dev-form :deep(.el-form-item:nth-child(2)),
.dev-form :deep(.el-form-item:nth-child(4)) { grid-column: 1 / -1; }
.dev-form :deep(.el-form-item) { margin-bottom: 14px; }
.dev-form :deep(.el-textarea) { width: 100%; }
.dev-switch-item :deep(.el-form-item__content) { min-height: 28px; }
.dev-form-actions { grid-column: 1 / -1; padding-top: 2px; }
.dev-hint { margin-left: 8px; font-size: 12px; }
.dev-alert { margin-bottom: 12px; }
.dev-add {
  display: flex;
  align-items: flex-start;
  flex-wrap: wrap;
  gap: 0 8px;
  padding: 10px 12px 2px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
}
.dev-add :deep(.el-form-item) { margin-bottom: 8px; margin-right: 0; }
.dev-token-row { display: flex; align-items: flex-start; gap: 8px; margin: 6px 0; }
.dev-token { flex: 1; word-break: break-all; font-size: 12px; }
.dev-tip { margin-top: 10px; line-height: 1.55; }
.dev-dlg-form :deep(.el-form-item) { margin-bottom: 14px; }
.w110 { width: 110px; }
.w130 { width: 130px; }
.w160 { width: 160px; }
.w180 { width: 180px; }
.w200 { width: 200px; }
.w-full { width: 100%; }
.mono { font-family: var(--el-font-family-mono, monospace); }
.small { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); }
@media (max-width: 599px) {
  .dev-bar { padding: 10px 10px 2px; }
  .dev-bar-add { margin-left: 0; }
  .dev-bar-total { flex-basis: 100%; }
  .dev-q { width: 100%; }
  .dev-bar :deep(.el-form-item) { width: 100%; }
  .dev-form { grid-template-columns: minmax(0, 1fr); }
  .dev-form :deep(.el-form-item:nth-child(2)),
  .dev-form :deep(.el-form-item:nth-child(4)) { grid-column: auto; }
  .w110, .w130, .w160, .w180, .w200 { width: 100%; }
}
</style>
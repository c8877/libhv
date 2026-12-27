<template>
  <div class="rev-pane">
    <el-card shadow="never" class="rev-card">
      <template #header>
        <div class="rev-head">
          <span>评分汇总</span>
          <span class="spacer" />
          <el-button size="small" :loading="loading" @click="load">刷新</el-button>
        </div>
      </template>
      <el-descriptions :column="isPhone ? 1 : 3" border size="small">
        <el-descriptions-item label="平均评分">
          <el-rate :model-value="avg" disabled allow-half size="small" />
          <span class="rev-avg">{{ avg.toFixed(1) }}</span>
        </el-descriptions-item>
        <el-descriptions-item label="评分人数">{{ summary.rating_count || 0 }}</el-descriptions-item>
        <el-descriptions-item label="评论数">{{ summary.review_count || 0 }}</el-descriptions-item>
      </el-descriptions>
      <div class="rev-dist">
        <div v-for="s in [5, 4, 3, 2, 1]" :key="s" class="rev-dist-row">
          <span class="rev-star">{{ s }} 星</span>
          <el-progress :percentage="distPct(s)" :stroke-width="8" :show-text="false" class="rev-bar" />
          <span class="muted rev-count">{{ hist[s - 1] || 0 }}</span>
        </div>
      </div>
    </el-card>

    <el-card shadow="never" class="rev-card">
      <template #header>
        <div class="rev-head">
          <span>{{ mine ? '修改我的评分' : '写评分/评论' }}</span>
          <span v-if="mine" class="muted small">当前 {{ mine.score }} 星</span>
        </div>
      </template>
      <el-alert v-if="!published" type="info" :closable="false" show-icon class="rev-alert"
                title="只有已发布的插件可以评分/评论" />
      <el-form v-else ref="formRef" :model="form" :rules="rules" label-width="84px" size="small"
               class="rev-form" :disabled="loading || saving">
        <el-form-item label="评分" prop="score">
          <el-rate v-model="form.score" :texts="SCORE_TEXTS" show-text />
        </el-form-item>
        <el-form-item label="评论" prop="content">
          <div class="rev-composer" @paste.capture="pasteImage" @dragover="allowImageDrop" @drop="dropImage">
            <div v-if="imageDraft" class="rev-composer-image">
              <el-button class="rev-image-thumb" plain aria-label="查看并标注截图" @click="marking = true">
                <img :src="imageDraft.url" alt="待提交的问题截图" />
              </el-button>
              <div class="rev-image-actions">
                <el-button link type="primary" @click="marking = true">
                  {{ imageDraft.annotations.length ? '标注（' + imageDraft.annotations.length + '）' : '画红框' }}
                </el-button>
                <el-button link type="danger" @click="clearImage">移除</el-button>
              </div>
            </div>
            <el-input v-model="form.content" type="textarea" :rows="3" maxlength="1000" show-word-limit
                      placeholder="描述遇到的问题，也可以直接粘贴截图" />
            <div class="rev-composer-tools">
              <el-upload :auto-upload="false" :show-file-list="false" accept="image/png,image/jpeg,image/webp" :on-change="selectImage">
                <el-button text :icon="Plus" aria-label="添加截图">截图</el-button>
              </el-upload>
              <span class="muted small">支持粘贴或拖入一张截图</span>
            </div>
          </div>
        </el-form-item>
        <el-form-item label="版本">
          <el-input v-model="form.version" placeholder="评价的版本，如 1.2.0（可选）" class="rev-ver" />
        </el-form-item>
        <el-form-item>
          <el-button type="primary" :loading="saving" @click="submit">
            {{ mine ? '更新评分' : '提交评分' }}
          </el-button>
          <el-button v-if="mine" :loading="saving" @click="removeMine">删除我的评分</el-button>
        </el-form-item>
      </el-form>
    </el-card>

    <el-card shadow="never" class="rev-card">
      <template #header>
        <div class="rev-head">
          <span>评论列表</span>
          <span class="muted small">共 {{ total }} 条</span>
        </div>
      </template>
      <AsyncState v-if="!loading && !rows.length" :empty="true" empty-text="还没有评论" />
      <template v-else>
        <el-table :data="rows" v-loading="loading" size="small" class="rev-table">
          <el-table-column label="用户" width="150">
            <template #default="{ row }">
              <span>{{ row.username || '—' }}</span>
              <el-tag v-if="row.user_id === mineId" size="small" effect="plain" class="rev-mine">我</el-tag>
            </template>
          </el-table-column>
          <el-table-column label="评分" width="150">
            <template #default="{ row }">
              <el-rate :model-value="row.score" disabled size="small" />
            </template>
          </el-table-column>
          <el-table-column label="评论" min-width="200">
            <template #default="{ row }">
              <div class="rev-content">{{ row.content || '（无文字评论）' }}</div>
              <div v-if="row.attachments?.length" class="rev-attachments">
                <a v-for="att in row.attachments" :key="att.id" :href="att.url" target="_blank" rel="noopener">
                  <img :src="att.url" :alt="'反馈截图 ' + att.id" class="rev-thumb" />
                </a>
                <span class="muted small">{{ row.attachments.length }} 张截图{{ row.attachments.some(a => a.annotations?.length) ? '，含红框' : '' }}</span>
              </div>
              <div class="muted small">
                {{ row.version ? '版本 ' + row.version + ' · ' : '' }}
                {{ fmtTime(row.updated_ms || row.created_ms) }}
                <el-tag v-if="row.iteration" size="small" effect="plain"
                        :type="row.iteration.fixed_version ? 'success' : 'info'" class="rev-hidden">
                  {{ iterationText(row.iteration) }}
                </el-tag>
                <el-tag v-if="row.status === 'hidden'" size="small" type="info" class="rev-hidden">已隐藏</el-tag>
              </div>
              <div v-if="feedbackProjects.length && row.content?.trim() && row.status !== 'hidden'" class="rev-actions">
                <el-button v-if="row.iteration" link type="primary" size="small" @click="viewIteration(row)">查看迭代</el-button>
                <el-button v-if="canAdopt(row)" link type="primary" size="small" @click="openAdopt(row)">采纳并迭代</el-button>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="canModerate" label="操作" width="110">
            <template #default="{ row }">
              <el-button link type="primary" size="small" :loading="busyId === row.id"
                         @click="toggleHidden(row)">
                {{ row.status === 'hidden' ? '恢复显示' : '隐藏' }}
              </el-button>
            </template>
          </el-table-column>
        </el-table>
        <div class="list-pager">
          <el-pagination v-model:current-page="page" :page-size="per" :total="total"
                         layout="prev, pager, next, total" background @current-change="load" />
        </div>
      </template>
    </el-card>
    <el-dialog v-model="marking" title="标注截图" :width="isPhone ? 'calc(100% - 24px)' : '720px'" @closed="drawing = null">
      <template v-if="imageDraft">
        <div class="rev-image-editor">
          <img :src="imageDraft.url" alt="用于标注的问题截图" draggable="false" />
          <!-- ui-allow: SVG 只用于在原图坐标上绘制红框，Element Plus 没有图片标注能力。 -->
          <svg class="rev-image-overlay" viewBox="0 0 100 100" preserveAspectRatio="none"
               @pointerdown="startBox" @pointermove="moveBox" @pointerup="finishBox" @pointercancel="drawing = null">
            <rect v-for="(box, index) in [...imageDraft.annotations, ...(drawing ? [drawing] : [])]" :key="index"
                  :x="box.x * 100" :y="box.y * 100" :width="box.width * 100" :height="box.height * 100"
                  fill="none" stroke="#ff0000" stroke-width="1.5" vector-effect="non-scaling-stroke" />
          </svg>
        </div>
        <div class="muted small">在截图上拖动鼠标或手指画红框。已标注 {{ imageDraft.annotations.length }} / 16 个区域。</div>
      </template>
      <template #footer>
        <el-button :disabled="!imageDraft?.annotations.length" @click="imageDraft.annotations.pop()">撤销上一个</el-button>
        <el-button type="primary" @click="marking = false">完成</el-button>
      </template>
    </el-dialog>

    <el-dialog v-model="adopt.open" title="采纳插件反馈" :width="isPhone ? 'calc(100% - 24px)' : '560px'">
      <el-descriptions :column="1" :label-width="88" border size="small">
        <el-descriptions-item label="问题版本">{{ adopt.row?.version || '未注明' }}</el-descriptions-item>
        <el-descriptions-item label="反馈原文"><div class="rev-content">{{ adopt.row?.content }}</div></el-descriptions-item>
      </el-descriptions>
      <el-form label-position="top" class="rev-adopt">
        <el-form-item label="基于哪个 IDE 项目修复">
          <el-select v-model="adopt.projectId" class="w-full">
            <el-option v-for="p in feedbackProjects" :key="p.id" :value="p.id"
                       :label="p.project_name + ' · ' + p.base_version + ' · #' + p.id" />
          </el-select>
        </el-form-item>
      </el-form>
      <el-alert type="info" :closable="false" show-icon title="打开 IDE 后确认修改范围、修复版本和编程 Agent；此处不会启动任务。" />
      <template #footer>
        <el-button @click="adopt.open = false">取消</el-button>
        <el-button type="primary" :disabled="!adopt.projectId" @click="prepareIteration">到 IDE 确认</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, onMounted, onUnmounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Plus } from '@element-plus/icons-vue'
import { useRouter } from 'vue-router'
import { Api } from '@/shared/api.js'
import { auth, can } from '@/shared/store.js'
import { timeShort as fmtTime } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import AsyncState from '@/components/AsyncState.vue'

const emit = defineEmits(['changed'])
const props = defineProps({
  kind: { type: String, required: true },
  pluginId: { type: String, required: true },
  pluginState: { type: String, default: 'published' },
  defaultVersion: { type: String, default: '' },
})
const { isPhone } = useBreakpoint()
const router = useRouter()
const feedbackProjects = ref([])
const adopt = reactive({ open: false, row: null, projectId: 0 })
function iterationText(it) {
  if (it.fixed_version) {
    const state = { unlisted: '修复已下架', deprecated: '修复已废弃' }[it.release_state] || '已发布修复'
    return state + ' ' + it.fixed_version + ' · ' + it.fixed_arch
  }
  if (it.release_state === 'pending') return '修复待审核'
  if (it.release_state === 'rejected') return '修复未获发布'
  return ({ queued: '迭代排队中', running: '迭代中', succeeded: '候选包待验证',
    failed: '迭代失败', cancelled: '迭代已取消', timeout: '迭代超时' })[it.status] || '已采纳'
}
function canAdopt(row) {
  const it = row.iteration
  return !it || (!it.fixed_version && it.release_state !== 'pending' && !['queued', 'running'].includes(it.status))
}
function openAdopt(row) {
  adopt.row = row
  adopt.projectId = feedbackProjects.value[0]?.id || 0
  adopt.open = true
}
function prepareIteration() {
  const row = adopt.row
  const p = feedbackProjects.value.find(p => p.id === adopt.projectId)
  if (!row || !p) return
  adopt.open = false
  router.push({ path: '/plugins', query: { view: 'develop', sub: 'ide', project: p.id,
    feedback: row.id, review_kind: props.kind, review_plugin: props.pluginId } })
}
function viewIteration(row) {
  router.push({ path: '/plugins', query: { view: 'develop', sub: 'ide', job: row.iteration.job_id } })
}
const SCORE_TEXTS = ['很差', '较差', '一般', '不错', '很棒']

const base = computed(() => '/api/v1/plugins/' + encodeURIComponent(props.kind) +
  '/' + encodeURIComponent(props.pluginId) + '/reviews')
const published = computed(() => props.pluginState === 'published')
const canModerate = computed(() => can('plugin.review') || can('plugin.write'))
const mineId = computed(() => (auth.me && auth.me.id) || 0)

const rows = ref([])
const total = ref(0)
const page = ref(1)
const per = 20
const loading = ref(false)
const summary = reactive({ rating_avg: 0, rating_count: 0, review_count: 0, ratings: [0, 0, 0, 0, 0] })
const mine = ref(null)
const form = reactive({ score: 0, content: '', version: '' })
const imageDraft = ref(null)
const marking = ref(false)
const drawing = ref(null)
const formRef = ref(null)
const saving = ref(false)
const busyId = ref(0)
let seq = 0

const rules = {
  score: [{
    required: true,
    validator: (rule, value, cb) => (Number(value) >= 1 && Number(value) <= 5)
      ? cb() : cb(new Error('请选择 1-5 星评分')),
    trigger: 'change',
  }],
  content: [{ max: 1000, message: '评论最多 1000 字', trigger: 'blur' }],
}

const avg = computed(() => Number(summary.rating_avg || 0))
const hist = computed(() => {
  const a = Array.isArray(summary.ratings) ? summary.ratings : []
  return [0, 1, 2, 3, 4].map((i) => Number(a[i] || 0))
})
function distPct(star) {
  const totalCount = summary.rating_count || 0
  if (!totalCount) return 0
  const n = hist.value[star - 1] || 0
  return Math.round((n / totalCount) * 100)
}

function setImage(file) {
  if (loading.value || saving.value) return
  if (!file || !['image/png', 'image/jpeg', 'image/webp'].includes(file.type)) {
    ElMessage.warning('只支持 PNG、JPEG 或 WebP 图片')
    return
  }
  if (file.size > 8 * 1024 * 1024) {
    ElMessage.warning('图片不能超过 8 MiB')
    return
  }
  clearImage()
  imageDraft.value = { file, url: URL.createObjectURL(file), annotations: [] }
}
function selectImage(uploadFile) { setImage(uploadFile?.raw) }
function pasteImage(event) {
  const clipboard = event.clipboardData
  const item = [...(clipboard?.items || [])].find(i => i.type.startsWith('image/'))
  const file = item?.getAsFile() || [...(clipboard?.files || [])].find(f => f.type.startsWith('image/'))
  if (!file) return
  event.preventDefault()
  setImage(file)
}
function allowImageDrop(event) {
  if (Array.from(event.dataTransfer?.types || []).includes('Files')) event.preventDefault()
}
function dropImage(event) {
  const files = event.dataTransfer?.files
  if (!files?.length) return
  event.preventDefault()
  setImage(files[0])
}
function clearImage() {
  marking.value = false
  if (imageDraft.value?.url) URL.revokeObjectURL(imageDraft.value.url)
  imageDraft.value = null
  drawing.value = null
}
function pointInOverlay(event) {
  const rect = event.currentTarget.getBoundingClientRect()
  return {
    x: Math.max(0, Math.min(1, (event.clientX - rect.left) / rect.width)),
    y: Math.max(0, Math.min(1, (event.clientY - rect.top) / rect.height)),
  }
}
function startBox(event) {
  if (!imageDraft.value || event.button !== 0) return
  if (imageDraft.value.annotations.length >= 16) {
    ElMessage.warning('最多标注 16 个区域')
    return
  }
  event.currentTarget.setPointerCapture?.(event.pointerId)
  const p = pointInOverlay(event)
  drawing.value = { start: p, x: p.x, y: p.y, width: 0, height: 0 }
}
function moveBox(event) {
  if (!drawing.value) return
  const p = pointInOverlay(event)
  const start = drawing.value.start
  drawing.value = {
    start,
    x: Math.min(start.x, p.x),
    y: Math.min(start.y, p.y),
    width: Math.abs(p.x - start.x),
    height: Math.abs(p.y - start.y),
  }
}
function finishBox(event) {
  if (!drawing.value || !imageDraft.value) return
  moveBox(event)
  const { x, y, width, height } = drawing.value
  if (width >= 0.01 && height >= 0.01)
    imageDraft.value.annotations.push({ x, y, width, height, color: '#ff0000', shape_type: 'rect', label: '' })
  drawing.value = null
}

function applyMine(m) {
  mine.value = m || null
  if (m) {
    form.score = Number(m.score) || 0
    form.content = m.content || ''
    form.version = m.version || ''
  } else {
    form.score = 0
    form.content = ''
    form.version = ''
  }
  if (formRef.value) formRef.value.clearValidate()
}

async function load() {
  const my = ++seq
  loading.value = true
  try {
    const q = new URLSearchParams()
    q.set('page', String(page.value))
    q.set('page_size', String(per))
    const [r, projects] = await Promise.all([
      Api.get(base.value + '?' + q.toString()),
      can('plugin.publish') || can('plugin.write')
        ? Api.get(base.value.replace(/reviews$/, 'feedback-projects')).catch(() => null) : null,
    ])
    if (my !== seq) return
    feedbackProjects.value = projects?.data || []
    rows.value = (r && r.items) || []
    total.value = (r && r.total) || rows.value.length
    if (r && r.summary) {
      summary.rating_avg = Number(r.summary.rating_avg || 0)
      summary.rating_count = Number(r.summary.rating_count || 0)
      summary.review_count = Number(r.summary.review_count || 0)
      summary.ratings = Array.isArray(r.summary.ratings) ? r.summary.ratings : [0, 0, 0, 0, 0]
    }
    if (r && 'mine' in r) applyMine(r.mine)
    if (r && r.page && r.page !== page.value) page.value = r.page
  } catch (e) {
    if (my === seq) {
      rows.value = []
      total.value = 0
    }
  } finally {
    if (my === seq) loading.value = false
  }
}

async function submit() {
  if (!formRef.value) return
  try {
    await formRef.value.validate()
  } catch (e) {
    return
  }
  saving.value = true
  try {
    const body = { score: form.score, content: form.content, version: form.version }
    if (imageDraft.value) {
      const att = imageDraft.value
      const bytes = new Uint8Array(await att.file.arrayBuffer())
      let binary = ''
      for (let i = 0; i < bytes.length; i += 0x8000) {
        binary += String.fromCharCode(...bytes.subarray(i, i + 0x8000))
      }
      body.image_mime = att.file.type
      body.image_base64 = btoa(binary)
      body.annotations = att.annotations
    }
    const r = await Api.post(base.value, body)
    if (r && r.summary) {
      summary.rating_avg = Number(r.summary.rating_avg || 0)
      summary.rating_count = Number(r.summary.rating_count || 0)
      summary.review_count = Number(r.summary.review_count || 0)
      summary.ratings = Array.isArray(r.summary.ratings) ? r.summary.ratings : [0, 0, 0, 0, 0]
    }
    if (r && 'mine' in r) applyMine(r.mine)
    clearImage()
    ElMessage.success('已提交评分')
    page.value = 1
    await load()
    emit('changed')
  } catch (e) {
    ElMessage.error('提交失败：' + (e.message || e))
  } finally {
    saving.value = false
  }
}

async function removeMine() {
  try {
    await ElMessageBox.confirm('删除你对这个插件的评分与评论？', '删除我的评分', { type: 'warning' })
  } catch (e) {
    return
  }
  saving.value = true
  try {
    await Api.del(base.value + '/mine')
    ElMessage.success('已删除')
    await load()
    emit('changed')
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  } finally {
    saving.value = false
  }
}

async function toggleHidden(row) {
  const next = row.status === 'hidden' ? 'visible' : 'hidden'
  busyId.value = row.id
  try {
    await Api.patch(base.value + '/' + row.id, { status: next })
    ElMessage.success(next === 'hidden' ? '已隐藏' : '已恢复显示')
    await load()
    emit('changed')
  } catch (e) {
    ElMessage.error('操作失败：' + (e.message || e))
  } finally {
    busyId.value = 0
  }
}

watch(() => props.defaultVersion, (v) => {
  if (!mine.value && v) form.version = v
})
watch(() => [props.kind, props.pluginId], () => {
  page.value = 1
  adopt.open = false
  clearImage()
  feedbackProjects.value = []
  rows.value = []
  total.value = 0
  applyMine(null)
  if (props.defaultVersion) form.version = props.defaultVersion
  load()
})

onMounted(() => {
  if (props.defaultVersion) form.version = props.defaultVersion
  load()
})

onUnmounted(clearImage)

defineExpose({ reload: load })
</script>

<style scoped>
.rev-adopt { margin-top: 14px; }
.rev-actions { display: flex; gap: 8px; flex-wrap: wrap; }
.rev-pane { display: flex; flex-direction: column; gap: 12px; min-width: 0; }
.rev-card :deep(.el-card__header) { padding: 10px 14px; }
.rev-card :deep(.el-card__body) { padding: 14px; }
.rev-head { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.rev-head .spacer { flex: 1; }
.rev-avg { margin-left: 8px; font-weight: 600; }
.rev-dist { margin-top: 12px; display: flex; flex-direction: column; gap: 4px; }
.rev-dist-row { display: flex; align-items: center; gap: 8px; }
.rev-star { width: 40px; font-size: 12px; color: var(--el-text-color-secondary); }
.rev-bar { flex: 1; }
.rev-count { width: 36px; text-align: right; font-size: 12px; }
.rev-alert { margin-bottom: 4px; }
.rev-form { max-width: 720px; }
.rev-ver { width: 220px; }
.rev-table { width: 100%; }
.rev-mine { margin-left: 6px; }
.rev-hidden { margin-left: 6px; }
.rev-content { white-space: pre-wrap; word-break: break-word; }
.rev-composer { width: 100%; min-width: 0; border: 1px solid var(--el-border-color); border-radius: var(--el-border-radius-base); }
.rev-composer:focus-within { border-color: var(--el-color-primary); }
.rev-composer :deep(.el-textarea__inner) { box-shadow: none; }
.rev-composer-image { display: flex; align-items: flex-start; gap: 8px; padding: 8px 10px 0; }
.rev-composer-tools { display: flex; flex-wrap: wrap; align-items: center; gap: 2px 6px; padding: 2px 10px 6px; }
.rev-image-actions { display: flex; flex-wrap: wrap; gap: 4px 8px; }
.rev-image-actions .el-button + .el-button { margin-left: 0; }
.rev-image-thumb { width: 82px; height: 64px; padding: 0; overflow: hidden; flex: none; }
.rev-image-thumb img { display: block; width: 80px; height: 62px; object-fit: contain; }
.rev-image-editor { position: relative; width: fit-content; max-width: 100%; margin: 0 auto 8px; line-height: 0; cursor: crosshair; touch-action: none; }
.rev-image-editor img { display: block; width: auto; height: auto; max-width: 100%; max-height: 56vh; }
.rev-image-overlay { position: absolute; inset: 0; width: 100%; height: 100%; }
.rev-attachments { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; margin: 5px 0; }
.rev-thumb { width: 56px; height: 42px; object-fit: cover; border: 1px solid var(--el-border-color); border-radius: 3px; }
.small { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); }
@media (max-width: 599px) {
  .rev-ver { width: 100%; }
}
</style>

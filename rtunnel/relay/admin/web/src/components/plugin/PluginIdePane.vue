<template>
  <div class="plugin-ide" :class="{ replaying: replay.active, 'ide-focus-mode': conversation.focus }">
    <div class="ide-top">
      <div class="ide-top-text">
        <h3>插件 IDE</h3>
        <div class="muted">
          通过对话开发 Agent / Relay / Client 插件。人工表单保留在「规范与模板检查」中。
        </div>
      </div>
      <div class="ide-top-actions">
        <el-button :disabled="!projectId" @click="openHistory">
          {{ historyCount ? '开发历史 (' + historyCount + ')' : '开发历史' }}
        </el-button>
        <el-button @click="openProjects">我的项目</el-button>
        <el-button @click="openPrompts">提示词库</el-button>
        <el-button @click="newProject">新建</el-button>
        <el-button @click="openTargetDrawer">配置编程 Agent</el-button>
        <el-button @click="openSpecDrawer">规范与模板检查</el-button>
        <el-button type="primary" :disabled="!canWrite" :loading="saving" @click="saveProject">
          保存草稿
        </el-button>
      </div>
    </div>

    <el-alert v-if="!canWrite" type="info" :closable="false" show-icon class="ide-alert"
              title="当前账号没有 plugin.publish / plugin.write 权限：可以填写表单并生成预览，但不能保存草稿；下载项目包需要是项目所有者或管理员" />
    <el-alert v-if="errorMsg" type="error" :title="errorMsg" show-icon class="ide-alert"
              @close="errorMsg = ''" />
    <el-alert v-if="replay.active" type="warning" :closable="false" show-icon class="ide-alert ide-replay-banner"
              :title="'正在回放开发历史：第 ' + (replay.index + 1) + ' / ' + replay.total + ' 步 · ' + ((replay.event && replay.event.title) || '')">
      <div class="replay-actions">
        <el-button size="small" :disabled="replay.index <= 0" @click="replayStep(-1)">上一步</el-button>
        <el-button size="small" type="primary" @click="toggleReplayPlay">{{ replay.playing ? '暂停' : '播放' }}</el-button>
        <el-button size="small" :disabled="replay.index >= replay.total - 1" @click="replayStep(1)">下一步</el-button>
        <el-button size="small" @click="stopReplay">退出回放</el-button>
        <span class="muted">回放期间表单只读，退出后保留当前步骤内容</span>
      </div>
    </el-alert>

    <el-card shadow="never" class="ide-card ide-conversation">
      <template #header>
        <div class="ide-card-head">
          <span>智能编程会话</span>
          <span v-if="projectName" class="muted">{{ projectName }}</span>
          <span class="spacer" />
          <el-tag v-if="conversation.loading" size="small">读取中</el-tag>
          <el-tag v-else-if="conversation.total" size="small">{{ conversation.total }} 条消息</el-tag>
          <el-button size="small" @click="conversation.focus = !conversation.focus">{{ conversation.focus ? '退出放大' : '放大会话' }}</el-button>
        </div>
      </template>
      <AsyncState :loading="conversation.loading" :error="conversation.historyError" :empty="!conversation.items.length" empty-text="还没有会话消息，输入需求开始智能开发" retryable @retry="loadConversation">
        <div class="ide-chat-messages">
          <div v-for="msg in conversation.items" :key="msg.id" class="ide-chat-msg" :class="'is-' + msg.role">
            <div class="ide-chat-role">{{ msg.role === 'user' ? (msg.source === 'feedback' ? '已采纳评论' : '你') : msg.role === 'assistant' ? '编程 Agent' : '系统' }}<span class="muted"> · {{ fmtTime(msg.ts_ms) }}</span></div>
            <div class="ide-chat-bubble"><div v-if="msg.text" class="ide-chat-text">{{ msg.text }}</div>
              <ul v-if="msg.meta?.vision?.observations?.length" class="ide-chat-evidence">
                <li v-for="(observation, index) in msg.meta.vision.observations" :key="index">{{ observation }}</li>
              </ul>
              <div v-if="msg.attachments?.length" class="ide-chat-images">
                <!-- ui-allow: Element Plus 没有聊天截图附件组件；这里只展示私有 API 返回的图片缩略图。 -->
                <img v-for="att in msg.attachments" :key="att.id" class="ide-chat-image" :src="messageImageUrl(msg, att)" :alt="'会话截图 ' + (att.position + 1)" />
              </div>
            </div>
          </div>
        </div>
      </AsyncState>
      <el-pagination v-if="conversation.total > conversationPageSize" :current-page="conversation.page"
                     :page-size="conversationPageSize" :total="conversation.total" :pager-count="5"
                     layout="prev, pager, next" @current-change="loadConversationPage" />
      <el-alert v-if="conversation.error" type="error" :closable="false" show-icon :title="conversation.error">
        <el-button v-if="conversation.pending" size="small" :disabled="conversation.sending || pipeline.running"
                   @click="sendConversation(true)">重试已保存的消息</el-button>
      </el-alert>
      <div class="ide-chat-composer" @paste.capture="pasteConversationImage">
        <div v-if="conversation.images.length" class="ide-chat-drafts">
          <div v-for="(image, index) in conversation.images" :key="image.key" class="ide-chat-draft">
            <img :src="image.url" :alt="'待发送截图 ' + (index + 1)" />
            <el-button circle size="small" type="danger" @click="removeConversationImage(index)">×</el-button>
          </div>
        </div>
        <el-input v-model="conversation.input" type="textarea" :rows="3" resize="vertical" maxlength="4000" show-word-limit
                  placeholder="描述要实现或修改的内容，也可以直接粘贴截图；Ctrl/Command + Enter 发送" @keydown="onConversationKeydown" />
        <div class="ide-chat-actions">
          <el-upload :auto-upload="false" :show-file-list="false" multiple accept="image/png,image/jpeg,image/webp" :on-change="selectConversationImages">
            <el-button>添加截图</el-button>
          </el-upload>
          <span class="muted">{{ conversation.images.length ? '已选 ' + conversation.images.length + ' 张截图（重复图片会忽略）' : '支持 PNG / JPEG / WebP，最多 6 张' }}</span>
          <span class="spacer" />
          <el-button type="primary" :loading="conversation.sending" :disabled="!canWrite || replay.active || pipeline.running || (!conversation.input.trim() && !conversation.images.length)" @click="sendConversation()">发送并开发</el-button>
        </div>
      </div>
    </el-card>

    <!-- 智能开发流水线：目标配置由顶部「配置编程 Agent」按钮弹出抽屉 -->
    <el-card shadow="never" class="ide-card ide-pipeline">
      <div class="pipeline-form">
        <el-alert v-if="feedbackError" type="error" :title="feedbackError" :closable="false" show-icon class="ide-ai-alert" />
        <el-card v-if="feedbackDraft" shadow="never" class="feedback-context">
          <template #header>采纳反馈 #{{ feedbackDraft.review.id }}</template>
          <el-descriptions :column="isPhone ? 1 : 2" :label-width="88" border size="small">
            <el-descriptions-item label="问题版本">{{ feedbackDraft.review.version || '未注明' }}</el-descriptions-item>
            <el-descriptions-item label="源码基线">{{ feedbackDraft.base }} · 项目 #{{ feedbackDraft.project }}</el-descriptions-item>
            <el-descriptions-item label="会话" :span="isPhone ? 1 : 2">{{ feedbackTargetText }}</el-descriptions-item>
            <el-descriptions-item label="反馈原文" :span="isPhone ? 1 : 2"><div class="feedback-copy">{{ feedbackDraft.review.content }}</div></el-descriptions-item>
            <el-descriptions-item v-if="feedbackDraft.review.attachments?.length" label="问题截图" :span="isPhone ? 1 : 2">
              <div class="feedback-images">
                <!-- ui-allow: Element Plus 没有图片标注预览组件，这里仅叠加不可交互的已保存红框。 -->
                <!-- ui-allow: 图片标注 SVG 不是弹层或交互控件，仅用于在原图上显示服务端保存的矩形。 -->
                <!-- ui-allow: 该包裹层仅用于定位图片上的标注，非弹层遮罩。 -->
                <div v-for="att in feedbackDraft.review.attachments" :key="att.id" class="feedback-image-wrap">
                  <img :src="att.url" :alt="'反馈截图 ' + att.id" class="feedback-image" />
                  <!-- ui-allow: Element Plus 没有图片标注预览组件，此 SVG 仅显示服务端保存的红框。 -->
                  <svg v-if="att.annotations?.length" class="feedback-image-overlay" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true">
                    <rect v-for="(box, index) in att.annotations" :key="index"
                          :x="Number(box.x || 0) * 100" :y="Number(box.y || 0) * 100"
                          :width="Number(box.width || 0) * 100" :height="Number(box.height || 0) * 100"
                          fill="none" stroke="#ff0000" stroke-width="1.2" vector-effect="non-scaling-stroke" />
                  </svg>
                </div>
              </div>
            </el-descriptions-item>
          </el-descriptions>
          <el-alert type="info" :closable="false" show-icon class="ide-ai-alert"
                    title="反馈原文仅供查阅。截图需要先由维护者分析并确认；只有下方经你确认的修改需求会交给编程 Agent。本任务使用只读／规划权限，不自动发布或部署。" />
          <el-alert v-if="feedbackAnalysisError" type="error" :closable="false" show-icon class="ide-ai-alert"
                    :title="feedbackAnalysisError" />
          <el-card v-if="feedbackDraft.review.attachments?.length" shadow="never" class="feedback-analysis">
            <template #header>截图分析</template>
            <el-alert v-if="!feedbackAnalysis" type="warning" :closable="false" show-icon
                      title="尚未分析截图。请先点击下方按钮，由已配置的视觉模型结合反馈文字和红框分析。" />
            <el-card v-else shadow="never" class="feedback-analysis-result">
              <template #header>分析结果</template>
              <pre class="feedback-analysis-text">{{ JSON.stringify(feedbackAnalysis.data || feedbackAnalysis.result || feedbackAnalysis, null, 2) }}</pre>
            </el-card>
            <el-descriptions v-if="feedbackAnalysis" :column="1" border size="small" class="feedback-confirm-status">
              <el-descriptions-item label="确认状态">{{ feedbackConfirmation ? '已确认，可提交给编程 Agent' : '待维护者确认' }}</el-descriptions-item>
            </el-descriptions>
            <div class="feedback-confirm-row">
              <el-button v-if="!feedbackAnalysis" type="primary" size="small" :loading="feedbackAnalysisLoading"
                         @click="analyzeFeedbackImage">分析截图</el-button>
              <template v-else-if="!feedbackConfirmation">
                <el-checkbox v-model="feedbackAnalysis.confirmed">我已核对截图、红框和分析结果，同意按下方修改需求迭代</el-checkbox>
                <el-button type="primary" size="small" :disabled="!feedbackAnalysis.confirmed"
                           :loading="feedbackAnalysis.confirming" @click="confirmFeedbackAnalysis">确认分析并绑定源码基线</el-button>
              </template>
            </div>
          </el-card>
        </el-card>
        <el-form ref="feedbackStartForm" :model="pipeline" :rules="feedbackStartRules" label-position="top" class="pipeline-el-form">
          <el-form-item :prop="feedbackDraft ? 'intent' : undefined"
                        :label="feedbackDraft ? '确认本次修改需求（请核对范围和验收标准）' : '开发需求（用自然语言描述即可，留空则沿用当前项目已有方案）'">
            <el-input v-model="pipeline.intent" type="textarea" :rows="2" resize="vertical"
                      placeholder="描述要开发的插件，例如：做一个 Agent 插件列出日志文件并查看最后 100 行"
                      maxlength="4000" show-word-limit />
          </el-form-item>
          <div class="pipeline-opts">
            <el-form-item v-if="feedbackDraft" label="修复版本" prop="fix_version">
              <el-input v-model="pipeline.fix_version" maxlength="40" placeholder="例如 1.2.1" class="w140" />
            </el-form-item>
            <el-form-item label="目标架构">
              <el-select v-model="pipeline.arch" class="w140">
                <el-option v-for="a in ARCHS" :key="a"
                           :label="a === 'all' ? '自动（宿主架构）' : a" :value="a" />
              </el-select>
            </el-form-item>
            <el-form-item label="编译失败最多修复次数">
              <el-input-number v-model="pipeline.max_fix" :min="0" :max="5" class="w140" />
            </el-form-item>
            <el-form-item label="AI 审查">
              <el-switch v-model="pipeline.verify_ai" />
            </el-form-item>
            <el-form-item v-if="!feedbackDraft" label="发布到插件中心">
              <el-switch v-model="pipeline.publish" :disabled="!canWrite" />
            </el-form-item>
            <el-form-item v-if="!feedbackDraft" label="部署到设备">
              <el-switch v-model="pipeline.deploy" :disabled="!canWrite"
                         @change="onPipelineDeployChange" />
            </el-form-item>
          </div>
          <div v-if="!feedbackDraft && (pipeline.publish || pipeline.deploy)" class="pipeline-opts">
            <el-form-item v-if="pipeline.publish" label="发布者（可选）">
              <el-input v-model="pipeline.publisher" clearable placeholder="默认使用插件元数据 publisher"
                        class="w220" />
            </el-form-item>
            <el-form-item v-if="pipeline.publish" label="更新说明（可选）">
              <el-input v-model="pipeline.changelog" clearable placeholder="默认首个版本说明"
                        class="w220" />
            </el-form-item>
            <el-form-item v-if="pipeline.deploy" label="部署目标设备" class="deploy-devids-item">
              <el-select v-model="pipeline.deploy_devids" multiple collapse-tags collapse-tags-tooltip
                         filterable placeholder="默认部署到目标设备" class="w-full">
                <el-option v-for="dv in ideTarget.devices" :key="dv.devid"
                           :label="(dv.name || dv.devid) + (dv.online ? '' : '（离线）')" :value="dv.devid" />
              </el-select>
            </el-form-item>
          </div>
        </el-form>
        <div class="ide-ai-actions">
          <el-button @click="openPipelineTasks">开发任务</el-button>
          <el-button v-if="!feedbackDraft" type="primary" :loading="pipeline.starting" :disabled="!canWrite || pipelineBusyForProject"
                     @click="startPipeline()">启动智能开发</el-button>
          <el-button v-if="projectId && form.sourceCode.trim() && !replay.active"
                     :loading="pipeline.starting" :disabled="!canWrite || pipelineBusyForProject"
                     :type="feedbackDraft ? 'primary' : 'default'"
                     @click="startPipeline(true)">{{ feedbackDraft ? '确认采纳并启动迭代' : '续开发当前源码' }}</el-button>
          <el-button v-if="feedbackDraft" @click="clearFeedbackDraft">退出反馈确认</el-button>
          <el-button :disabled="!pipeline.job" :loading="pipeline.polling"
                     @click="pollPipeline(true)">刷新进度</el-button>
          <el-button v-if="pipeline.running && canWrite" type="danger" plain :loading="pipeline.cancelling"
                     :disabled="!!pipeline.job?.cancel_requested"
                     @click="cancelPipeline">取消任务</el-button>
          <span v-if="!feedbackDraft" class="muted">{{ projectId && form.sourceCode.trim()
            ? '续开发以已保存源码为准。修改草稿后请先保存；产物不会自动发布或部署。'
            : '只需填写需求即可启动；刷新后可从开发任务列表继续查看进度。' }}</span>
        </div>
        <el-alert v-if="pipeline.error" type="error" :title="pipeline.error" show-icon
                  class="ide-ai-alert" @close="pipeline.error = ''" />
        <div v-if="pipeline.job" class="pipeline-job">
          <el-alert v-if="jobFeedback" type="info" :closable="false" show-icon class="ide-ai-alert"
                    :title="'反馈 #' + jobFeedback.review_id + ' · 问题版本 ' + (jobFeedback.reported_version || '未注明') + ' · 修复版本 ' + jobFeedback.fix_version" />
          <el-descriptions :column="isPhone ? 1 : 3" border size="small" class="preview-desc">
            <el-descriptions-item label="作业">#{{ pipeline.job.id }} · 项目 #{{ pipeline.job.project_id }}</el-descriptions-item>
            <el-descriptions-item label="状态">
              <el-tag :type="jobStatusType(pipeline.job.status)" size="small">
                {{ pipeline.running && pipeline.job.cancel_requested ? '正在取消' : jobStatusText(pipeline.job.status) }}
              </el-tag>
              <span v-if="pipeline.job.stage" class="muted"> · 当前阶段 {{ stageLabel(pipeline.job.stage) }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="目标">
              {{ (pipeline.job.target && pipeline.job.target.devid) || '—' }}
              <span v-if="pipeline.job.target && pipeline.job.target.agent" class="muted">
                / {{ pipeline.job.target.agent }}
              </span>
            </el-descriptions-item>
            <el-descriptions-item label="开始 / 完成">
              {{ fmtTime(pipeline.job.created_ms) }} / {{ pipeline.job.finished_ms ? fmtTime(pipeline.job.finished_ms) : '—' }}
            </el-descriptions-item>
            <el-descriptions-item label="模型">
              {{ (pipeline.job.target && pipeline.job.target.model) || '默认' }}
            </el-descriptions-item>
            <el-descriptions-item label="工作模式">
              {{ (pipeline.job.target && pipeline.job.target.mode) || '跟随 Agent 默认' }}
            </el-descriptions-item>
            <el-descriptions-item label="编程权限">
              {{ (pipeline.job.target && pipeline.job.target.permission_mode) || '跟随 Agent 默认' }}
            </el-descriptions-item>
            <el-descriptions-item label="结果">
              <span v-if="pipeline.job.error" class="pipe-error">{{ pipeline.job.error }}</span>
              <span v-else-if="pipeline.job.status === 'succeeded'">全部阶段完成</span>
              <span v-else class="muted">{{ pipeline.running ? '执行中…' : '—' }}</span>
            </el-descriptions-item>
            <el-descriptions-item v-if="pipeline.running" label="阶段进度">
              <el-progress :percentage="pipelinePercent" :stroke-width="8" :format="() => pipelineStageCount" />
            </el-descriptions-item>
            <el-descriptions-item v-if="pipeline.job.heartbeat_ms" label="调度心跳">
              {{ fmtTime(pipeline.job.heartbeat_ms) }}
            </el-descriptions-item>
            <el-descriptions-item v-if="pipelineProgress.device_job_id || pipelineProgress.phase" label="设备执行">
              {{ pipelinePhaseText }}
              <span v-if="pipelineProgress.device_job_id" class="muted">
                · {{ Math.floor((pipelineProgress.elapsed_ms || 0) / 1000) }} 秒 · 输出 {{ fmtBytes(pipelineProgress.output_bytes) }}
              </span>
            </el-descriptions-item>
          </el-descriptions>
          <el-table :data="pipelineStages" size="small" class="pipe-table">
            <el-table-column label="阶段" width="110">
              <template #default="{ row }">{{ stageLabel(row.name) }}</template>
            </el-table-column>
            <el-table-column label="状态" width="96">
              <template #default="{ row }">
                <el-tag size="small" :type="stageStatusType(row.status)">
                  {{ stageStatusText(row.status) }}
                </el-tag>
              </template>
            </el-table-column>
            <el-table-column label="耗时" width="90">
              <template #default="{ row }">{{ stageDuration(row) }}</template>
            </el-table-column>
            <el-table-column label="详情" min-width="240">
              <template #default="{ row }">
                <div v-for="(line, li) in stageDetailLines(row)" :key="li" class="pipe-line">{{ line }}</div>
                <div v-if="row.error" class="pipe-error">{{ row.error }}</div>
              </template>
            </el-table-column>
          </el-table>
          <div v-if="feedbackChanges.length" class="pipeline-result">
            <div class="ide-sec-title">修改摘要</div>
            <el-collapse>
              <el-collapse-item v-for="(d, i) in feedbackChanges" :key="d.path + i" :title="d.path || '规格'" :name="i">
                <el-descriptions :column="1" border size="small">
                  <el-descriptions-item v-if="d.before !== undefined" label="原内容"><div class="feedback-copy mono">{{ d.before }}</div></el-descriptions-item>
                  <el-descriptions-item v-if="d.after !== undefined" label="新内容"><div class="feedback-copy mono">{{ d.after }}</div></el-descriptions-item>
                </el-descriptions>
              </el-collapse-item>
            </el-collapse>
          </div>
          <div v-if="pipelineResult.length" class="pipeline-result">
            <div class="ide-sec-title">产物与发布部署结果</div>
            <el-descriptions :column="isPhone ? 1 : 2" border size="small">
              <el-descriptions-item v-for="it in pipelineResult" :key="it.label" :label="it.label">
                <span class="mono pipe-result-val">{{ it.value }}</span>
              </el-descriptions-item>
            </el-descriptions>
          </div>
          <div v-if="jobFeedback && pipeline.job.status === 'succeeded'" class="ide-ai-actions">
            <el-button @click="downloadFeedbackPackage">下载候选包</el-button>
            <el-tag v-if="pipeline.job.feedback_release" size="small">{{ ({ published: '修复已发布', pending: '修复待审核', rejected: '修复已驳回', unlisted: '修复版本已下架', deprecated: '修复版本已废弃' })[pipeline.job.feedback_release] }}</el-tag>
            <el-button v-if="canWrite && !pipeline.job.feedback_release && releasedJob !== pipeline.job.id" type="primary"
                       @click="feedbackPublish.open = true">确认回归并提交修复版本</el-button>
            <el-button link type="primary" @click="goToFeedback">返回插件评论</el-button>
          </div>
        </div>
      </div>
    </el-card>

    <el-dialog v-model="feedbackPublish.open" title="提交反馈修复版本" :width="isPhone ? 'calc(100% - 24px)' : '560px'">
      <el-alert type="warning" :closable="false" show-icon title="流水线完成不代表用户问题已复现并修复。请先使用该候选包执行针对性回归。" />
      <el-form ref="feedbackPublishForm" :model="feedbackPublish" :rules="feedbackPublishRules" label-position="top" class="feedback-context">
        <el-form-item label="已执行的回归步骤和结果" prop="verification">
          <el-input v-model="feedbackPublish.verification" type="textarea" :rows="3" maxlength="1600" show-word-limit />
        </el-form-item>
        <el-form-item label="版本更新说明" prop="changelog">
          <el-input v-model="feedbackPublish.changelog" type="textarea" :rows="2" maxlength="1600" show-word-limit />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="feedbackPublish.open = false">取消</el-button>
        <el-button type="primary" :loading="feedbackPublish.busy" @click="submitFeedbackRelease">确认提交</el-button>
      </template>
    </el-dialog>

    <el-drawer v-model="pipeline.tasksOpen" title="智能开发任务" :size="isPhone ? '100%' : '920px'">
      <div class="pipeline-opts task-toolbar">
        <el-select v-model="pipeline.taskStatus" clearable placeholder="全部状态" class="w140" @change="resetPipelineTaskPage">
          <el-option label="排队中" value="queued" /><el-option label="运行中" value="running" />
          <el-option label="成功" value="succeeded" /><el-option label="失败" value="failed" />
          <el-option label="已取消" value="cancelled" /><el-option label="超时" value="timeout" />
        </el-select>
        <el-select v-model="pipeline.taskDevid" clearable filterable placeholder="全部设备" class="w220" @change="resetPipelineTaskPage">
          <el-option v-for="dv in ideTarget.devices" :key="dv.devid" :label="dv.name || dv.devid" :value="dv.devid" />
        </el-select>
        <el-button @click="loadPipelineTasks">刷新</el-button>
      </div>
      <AsyncState :loading="pipeline.tasksLoading" :error="pipeline.tasksError" :empty="!pipeline.tasks.length" empty-text="暂无开发任务" retryable @retry="loadPipelineTasks">
        <el-table :data="pipeline.tasks" size="small">
          <el-table-column label="任务" min-width="150">
            <template #default="{ row }">
              <div>#{{ row.id }} · {{ row.title || '智能开发' }}</div>
              <div v-if="isPhone" class="muted">{{ row.device_id }} · {{ stageLabel(row.stage) }}</div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="设备" min-width="130" prop="device_id" show-overflow-tooltip />
          <el-table-column label="状态" width="84"><template #default="{ row }"><el-tag size="small" :type="jobStatusType(row.status)">{{ row.cancel_requested && row.status === 'running' ? '正在取消' : jobStatusText(row.status) }}</el-tag></template></el-table-column>
          <el-table-column v-if="!isPhone" label="阶段" width="100"><template #default="{ row }">{{ stageLabel(row.stage) }}</template></el-table-column>
          <el-table-column v-if="!isPhone" label="更新时间" width="140"><template #default="{ row }">{{ fmtTime(row.updated_ms) }}</template></el-table-column>
          <el-table-column label="操作" width="80"><template #default="{ row }"><el-button link type="primary" @click="selectPipelineTask(row)">查看</el-button></template></el-table-column>
        </el-table>
        <div class="list-pager"><el-pagination :current-page="pipeline.tasksPage" :page-size="pipeline.tasksPageSize" :total="pipeline.tasksTotal" :layout="isPhone ? 'prev, pager, next' : 'prev, pager, next, total'" :pager-count="5" background @current-change="(p) => { pipeline.tasksPage = p; loadPipelineTasks() }" /></div>
      </AsyncState>
    </el-drawer>

    <el-drawer v-model="targetDrawerOpen" title="配置设备编程 Agent" :size="isPhone ? '100%' : '640px'"
               class="target-drawer">
      <el-form label-position="top" class="target-row">
        <el-form-item label="目标设备" class="target-item">
          <el-select v-model="ideTarget.devid" filterable clearable placeholder="选择已授权的设备"
                     :loading="ideTarget.loading" class="w-full" @change="onTargetDeviceChange">
            <el-option v-for="dv in ideTarget.devices" :key="dv.devid"
                       :label="(dv.name || dv.devid) + (dv.online ? '' : '（离线）')" :value="dv.devid">
              <span>{{ dv.name || dv.devid }}</span>
              <span class="muted opt-meta">{{ dv.name ? ' · ' + dv.devid : '' }} · {{ dv.online ? '在线' : '离线' }} · v{{ dv.version || '-' }}</span>
            </el-option>
          </el-select>
        </el-form-item>
        <el-form-item label="编程 Agent 类型" class="target-item">
          <el-select v-model="ideTarget.agent" :disabled="!ideTarget.devid" :loading="ideTarget.loading"
                     placeholder="选择设备上的编程 Agent" class="w-full" @change="onTargetAgentChange">
            <el-option v-for="ag in ideTarget.agents" :key="ag.agent"
                       :label="agentOptionLabel(ag)" :value="ag.agent" :disabled="!ag.available" />
          </el-select>
        </el-form-item>
        <el-form-item v-if="selectedAgentInfo && (selectedAgentInfo.modes || []).length" label="工作模式" class="target-item">
          <el-select v-model="ideTarget.mode" filterable clearable default-first-option
                     :disabled="!ideTarget.devid || !selectedAgentInfo" :loading="ideTarget.loading"
                     placeholder="跟随 Agent 默认" class="w-full" @change="saveTargetPrefs">
            <el-option v-for="m in selectedAgentInfo.modes || []" :key="m.value"
                       :label="m.label || m.value" :value="m.value" />
          </el-select>
          <div class="field-hint">决定 Agent 的工作方式（工具/提示词/流程）：如 DeepSeek 标准模式 33 个工具直调，PTC 模式只暴露 run_code；与编程权限独立。续聊历史会话沿用会话记录的预设。</div>
        </el-form-item>
        <el-form-item label="编程权限" class="target-item">
          <el-select v-model="ideTarget.permission_mode" filterable clearable default-first-option
                     :disabled="!ideTarget.devid || !selectedAgentInfo" :loading="ideTarget.loading"
                     placeholder="跟随 Agent 默认" class="w-full" @change="saveTargetPrefs">
            <el-option v-for="m in (selectedAgentInfo && selectedAgentInfo.permissions) || []" :key="m.value"
                       :label="m.label || m.value" :value="m.value" />
          </el-select>
          <div class="field-hint">只影响执行权限（沙箱/审批），不改变工作模式与模型规格；留空跟随设备上的 Agent 配置。</div>
        </el-form-item>
        <el-form-item label="模型（可选）" class="target-item">
          <el-select v-model="ideTarget.model" filterable clearable allow-create default-first-option
                     :disabled="!ideTarget.devid" :loading="ideTarget.loading"
                     :placeholder="modelPlaceholder" class="w-full" @change="saveTargetPrefs">
            <el-option v-for="m in (selectedAgentInfo && selectedAgentInfo.models) || []" :key="m.value"
                       :label="m.label || m.value" :value="m.value" />
          </el-select>
        </el-form-item>
        <el-form-item label=" " class="target-item target-refresh">
          <el-button :loading="ideTarget.loading" @click="loadIdeTargets(ideTarget.devid)">刷新设备/Agent</el-button>
        </el-form-item>
      </el-form>
      <el-alert v-if="ideTarget.error" type="warning" :title="ideTarget.error" :closable="false"
                show-icon class="ide-ai-alert" />
      <el-alert v-if="!ideTarget.devid" type="info" :closable="false" show-icon class="ide-ai-alert"
                title="请选择目标设备；选择后将通过 rtunnel-agent 调用该设备上的编程 Agent 执行智能开发流水线" />
      <el-descriptions v-if="selectedAgentInfo" :column="isPhone ? 1 : 2" border size="small"
                       class="target-desc">
        <el-descriptions-item label="Agent">{{ selectedAgentInfo.agent }}</el-descriptions-item>
        <el-descriptions-item label="可用 / 版本">
          <el-tag size="small" :type="selectedAgentInfo.available ? 'success' : 'danger'">
            {{ selectedAgentInfo.available ? '可用' : '不可用' }}
          </el-tag>
          <span class="mono"> {{ selectedAgentInfo.version || selectedAgentInfo.installed_version || '-' }}</span>
        </el-descriptions-item>
        <el-descriptions-item label="托管安装">{{ selectedAgentInfo.managed ? '是' : '否' }}</el-descriptions-item>
        <el-descriptions-item label="默认模型">{{ selectedAgentInfo.model || '—' }}</el-descriptions-item>
        <el-descriptions-item label="命令">
          <span class="mono">{{ selectedAgentInfo.command || ideTarget.default_agent || '—' }}</span>
        </el-descriptions-item>
        <el-descriptions-item label="解析路径">
          <span class="mono">{{ selectedAgentInfo.resolved || '—' }}</span>
        </el-descriptions-item>
        <el-descriptions-item label="安装包">
          <span class="mono">{{ selectedAgentInfo.install_package || '—' }}</span>
        </el-descriptions-item>
      </el-descriptions>
      <template #footer>
        <div class="target-drawer-foot">
          <span class="muted">配置按当前登录账号保存，下次登录进入自动恢复</span>
          <el-button type="primary" @click="closeTargetDrawer">完成</el-button>
        </div>
      </template>
    </el-drawer>

    <!-- 三类宿主框架（仅第一步展示，页签切换即选用对应宿主） -->
    <el-card v-if="step === 0" shadow="never" class="ide-card">
      <template #header>
        <div class="ide-card-head">
          <span>三类宿主插件框架</span>
          <span class="muted">按宿主分流：Agent（设备侧）/ Relay（管理面同进程）/ Client（客户端本机），切换页签即选用</span>
        </div>
      </template>
      <AsyncState :loading="hostsLoading" :error="hostsError" :empty="!hosts.length"
                  empty-text="暂无宿主框架目录" retryable @retry="loadHosts">
        <el-tabs v-model="form.kind" class="host-tabs" @tab-change="onKindChange">
          <el-tab-pane v-for="h in hosts" :key="h.kind" :name="h.kind" :label="h.name">
            <div class="host-pane">
              <div class="host-pane-head">
                <el-tag size="small" effect="plain">{{ h.kind }}</el-tag>
                <span class="muted">当前宿主：切换页签会套用该宿主的默认元数据与能力边界</span>
              </div>
              <el-descriptions :column="isPhone ? 1 : 2" border size="small"
                               :label-width="isPhone ? '80px' : '104px'" class="host-desc">
                <el-descriptions-item label="宿主">{{ h.host }}</el-descriptions-item>
                <el-descriptions-item label="源码目录"><span class="mono">{{ h.source_dir }}</span></el-descriptions-item>
                <el-descriptions-item label="产物"><span class="mono">{{ h.artifact }}</span></el-descriptions-item>
                <el-descriptions-item label="插件目录"><span class="mono">{{ h.plugin_dir }}</span></el-descriptions-item>
                <el-descriptions-item label="数据目录"><span class="mono">{{ h.data_dir }}</span></el-descriptions-item>
                <el-descriptions-item label="安装">{{ h.install }}</el-descriptions-item>
                <el-descriptions-item label="调用">{{ h.call }}</el-descriptions-item>
                <el-descriptions-item label="发布">{{ h.publish }}</el-descriptions-item>
                <el-descriptions-item label="权限">
                  <el-tag v-for="p in (h.permissions || [])" :key="p" size="small" class="ide-tag">{{ p }}</el-tag>
                </el-descriptions-item>
                <el-descriptions-item label="能力">
                  <el-tag v-for="cap in capabilityList(h)" :key="cap.key" size="small"
                          :type="cap.on ? 'success' : 'info'" class="ide-tag">{{ cap.label }}</el-tag>
                </el-descriptions-item>
                <el-descriptions-item label="默认值">
                  <span class="mono">{{ defaultsText(h.defaults) }}</span>
                </el-descriptions-item>
                <el-descriptions-item v-if="(h.notes || []).length" label="说明">
                  <div v-for="n in h.notes" :key="n" class="host-note">· {{ n }}</div>
                </el-descriptions-item>
              </el-descriptions>
            </div>
          </el-tab-pane>
        </el-tabs>
      </AsyncState>
    </el-card>

    <el-drawer v-model="conversation.specOpen" title="规范与模板检查" :size="isPhone ? '100%' : '920px'" class="spec-drawer">
      <el-steps :active="step" align-center finish-status="success" class="ide-steps">
        <el-step v-for="(s, i) in STEPS" :key="s">
          <template #title>
            <span class="step-link" :class="{ current: i === step }" @click="goStep(i)">{{ isPhone ? STEP_SHORT[i] : s }}</span>
          </template>
        </el-step>
      </el-steps>
      <div class="muted spec-drawer-hint">人工填表模式仅用于核对当前插件是否符合宿主规范、UI Schema 和模板要求；真正开发请回到上方智能编程会话。</div>
      <div class="spec-drawer-actions"><el-button type="primary" :loading="analyzing" @click="analyze(true)">检查当前规范</el-button><el-tag v-if="preview" type="success">已有规范预览</el-tag></div>
      <el-form ref="metaRef" :model="form" :rules="metaRules" label-position="top" class="ide-form">
      <!-- 1. 宿主与元数据 -->
      <template v-if="step === 0">
        <div class="ide-section">
          <div class="ide-sec-title">基础信息</div>
          <div class="form-grid">
            <el-form-item label="项目名称（草稿名）">
              <el-input v-model="projectName" placeholder="留空时使用插件名称" />
            </el-form-item>
            <el-form-item label="插件 ID" prop="plugin.id">
              <el-input v-model="form.plugin.id" placeholder="sysop-host（小写字母开头，2-40 位）" />
            </el-form-item>
            <el-form-item label="显示名称" prop="plugin.name">
              <el-input v-model="form.plugin.name" placeholder="插件中心展示名称" />
            </el-form-item>
            <el-form-item label="版本" prop="plugin.version">
              <el-input v-model="form.plugin.version" placeholder="0.1.0（SemVer）" />
            </el-form-item>
            <el-form-item label="目标架构" prop="plugin.arch">
              <el-select v-model="form.plugin.arch" class="w-full">
                <el-option v-for="a in ARCHS" :key="a" :label="a" :value="a" />
              </el-select>
            </el-form-item>
            <el-form-item label="插件类型" prop="plugin.type">
              <el-select v-model="form.plugin.type" class="w-full" @change="onPluginTypeChange">
                <el-option v-for="t in typeOptions" :key="t.key" :label="t.name + '（' + t.key + '）'" :value="t.key" />
              </el-select>
            </el-form-item>
            <el-form-item label="功能分类" prop="plugin.category">
              <el-select v-model="form.plugin.category" class="w-full">
                <el-option v-for="c in categoryOptions" :key="c.key" :label="c.name + '（' + c.key + '）'" :value="c.key" />
              </el-select>
            </el-form-item>
            <el-form-item label="发布者 devkey">
              <el-input v-model="form.plugin.publisher" placeholder="留空默认 official，发布前改成所在开发者 devkey" />
            </el-form-item>
            <el-form-item label="许可证" prop="plugin.license">
              <el-input v-model="form.plugin.license" placeholder="BSD-3-Clause" />
            </el-form-item>
            <el-form-item label="最低宿主版本">
              <el-input v-model="form.plugin.host_min" placeholder="1.6.220" />
            </el-form-item>
            <el-form-item label="默认启用">
              <el-switch v-model="form.plugin.default_enabled" active-text="true" inactive-text="false" />
            </el-form-item>
            <el-form-item label="标签">
              <el-select v-model="form.plugin.tags" multiple filterable allow-create
                         default-first-option placeholder="输入后回车，最多 8 个" class="w-full">
                <el-option v-for="t in tagOptions" :key="t" :label="t" :value="t" />
              </el-select>
            </el-form-item>
            <el-form-item label="关键词">
              <el-select v-model="form.plugin.keywords" multiple filterable allow-create
                         default-first-option placeholder="输入后回车，最多 16 个" class="w-full" />
            </el-form-item>
            <el-form-item label="插件描述" prop="plugin.description" class="form-span">
              <el-input v-model="form.plugin.description" type="textarea" :rows="2"
                        placeholder="插件做什么、解决什么问题" />
            </el-form-item>
            <el-form-item label="变更日志" prop="plugin.changelog" class="form-span">
              <el-input v-model="form.plugin.changelog" type="textarea" :rows="2"
                        placeholder="首个版本说明" />
            </el-form-item>
          </div>
        </div>
      </template>

      <!-- 2. 需求分析与功能建模 -->
      <template v-else-if="step === 1">
        <div class="ide-section">
          <div class="ide-sec-title">需求分析（用于生成 docs/01-requirements.md）</div>
          <div class="form-grid">
            <el-form-item label="需求背景" class="form-span">
              <el-input v-model="form.requirements.background" type="textarea" :rows="3"
                        placeholder="为什么需要这个插件、当前痛点是什么" />
            </el-form-item>
            <el-form-item label="目标" class="form-span">
              <el-input v-model="form.requirements.goal" type="textarea" :rows="2"
                        placeholder="完成后应达到的效果（留空按操作标题生成默认目标）" />
            </el-form-item>
            <el-form-item label="使用角色">
              <el-input v-model="form.requirements.users" placeholder="如：设备管理员、运维工程师" />
            </el-form-item>
            <el-form-item label="验收标准" class="form-span">
              <el-input v-model="form.requirements.acceptance" type="textarea" :rows="2"
                        placeholder="怎样算验证通过（留空用通用构建/调用清单）" />
            </el-form-item>
            <el-form-item label="输入" class="form-span">
              <el-input v-model="form.requirements.inputs" type="textarea" :rows="2"
                        placeholder="设备信息、用户参数、外部数据等" />
            </el-form-item>
            <el-form-item label="输出" class="form-span">
              <el-input v-model="form.requirements.outputs" type="textarea" :rows="2"
                        placeholder="返回给界面/调用方的数据或动作结果" />
            </el-form-item>
            <el-form-item label="非目标" class="form-span">
              <el-input v-model="form.requirements.non_goals" type="textarea" :rows="2"
                        placeholder="本插件明确不做的事情" />
            </el-form-item>
            <el-form-item label="约束条件" class="form-span">
              <el-input v-model="form.requirements.constraints" type="textarea" :rows="2"
                        placeholder="权限、宿主能力、性能或安全约束" />
            </el-form-item>
            <el-form-item label="典型场景" class="form-span">
              <el-select v-model="form.requirements.scenarios" multiple filterable allow-create
                         default-first-option placeholder="输入场景后回车，最多 20 项" class="w-full" />
            </el-form-item>
          </div>
        </div>
      </template>

      <!-- 3. 功能建模：能力与 ops -->
      <template v-else-if="step === 2">
        <div class="ide-section">
          <div class="ide-sec-title">宿主能力选择</div>
          <div class="form-grid">
            <el-form-item label="root_call 特权调用">
              <el-switch v-model="form.capabilities.root_call" :disabled="form.kind !== 'agent'" />
              <div class="field-hint">{{ form.kind === 'agent' ? '经 rtunnel-agent-root 白名单 op 执行特权操作' : '仅 Agent 宿主具备 root 辅助服务' }}</div>
            </el-form-item>
            <el-form-item label="background 后台任务">
              <el-switch v-model="form.capabilities.background" />
              <div class="field-hint">后台任务会生成 rt_plugin_busy，避免空闲回收中断</div>
            </el-form-item>
            <el-form-item label="persist_data 持久化数据">
              <el-switch v-model="form.capabilities.persist_data" />
              <div class="field-hint">生成 dataPath 辅助函数，只写宿主 data_dir</div>
            </el-form-item>
            <el-form-item label="stream 流式输出">
              <el-switch v-model="form.capabilities.stream" :disabled="form.kind !== 'agent'" />
              <div class="field-hint">{{ form.kind === 'agent' ? '生成 rt_plugin_stream 模板' : '当前宿主没有流式消费者' }}</div>
            </el-form-item>
          </div>
        </div>

        <div class="ide-section">
          <div class="ide-sec-row">
            <div class="ide-sec-title">功能建模：操作（ops，最多 {{ limits.ops_max || 20 }} 个）</div>
            <el-button size="small" type="primary" plain :disabled="form.ops.length >= (limits.ops_max || 20)"
                       @click="addOp">添加操作</el-button>
          </div>
          <el-card v-for="(op, oi) in form.ops" :key="oi" shadow="never" class="op-card">
            <template #header>
              <div class="ide-unit-head">
                <span>操作 {{ oi + 1 }} · {{ op.name || '未命名' }}</span>
                <el-button link type="danger" size="small" :disabled="form.ops.length <= 1"
                           @click="removeOp(oi)">删除</el-button>
              </div>
            </template>
            <div class="form-grid">
              <el-form-item label="操作名（name）">
                <el-input v-model="op.name" placeholder="list_items（小写字母开头，a-z0-9_）" />
              </el-form-item>
              <el-form-item label="显示标题">
                <el-input v-model="op.title" placeholder="列出条目" />
              </el-form-item>
              <el-form-item label="超时（ms）">
                <el-input-number v-model="op.timeout_ms" :min="100" :max="120000" :step="500"
                                 controls-position="right" class="w-full" />
              </el-form-item>
              <el-form-item label="写操作">
                <el-switch v-model="op.write" active-text="写（校验权限并审计）" inactive-text="读" />
              </el-form-item>
              <el-form-item label="操作说明" class="form-span">
                <el-input v-model="op.description" type="textarea" :rows="2"
                          placeholder="这个操作做什么、参数含义、返回什么" />
              </el-form-item>
            </div>

            <div class="sub-list">
              <div class="sub-head">
                <span>参数（{{ op.params.length }}）</span>
                <el-button size="small" link type="primary" @click="addParam(op)">添加参数</el-button>
              </div>
              <div v-for="(p, pi) in op.params" :key="pi" class="sub-row">
                <el-input v-model="p.name" placeholder="参数名" />
                <el-select v-model="p.type" class="w120">
                  <el-option v-for="t in PARAM_TYPES" :key="t" :label="t" :value="t" />
                </el-select>
                <el-input v-model="p.desc" placeholder="参数说明" />
                <el-switch v-model="p.required" active-text="必填" />
                <el-button link type="danger" @click="op.params.splice(pi, 1)">删除</el-button>
              </div>
            </div>

            <div class="sub-list">
              <div class="sub-head">
                <span>返回字段（{{ op.returns.length }}）</span>
                <el-button size="small" link type="primary" @click="addReturn(op)">添加返回字段</el-button>
              </div>
              <div v-for="(r, ri) in op.returns" :key="ri" class="sub-row">
                <el-input v-model="r.key" placeholder="字段名" />
                <el-select v-model="r.type" class="w120">
                  <el-option v-for="t in PARAM_TYPES" :key="t" :label="t" :value="t" />
                </el-select>
                <el-input v-model="r.desc" placeholder="字段说明" />
                <span class="sub-spacer" />
                <el-button link type="danger" @click="op.returns.splice(ri, 1)">删除</el-button>
              </div>
            </div>
          </el-card>
        </div>
      </template>

      <!-- 4. 界面建模 -->
      <template v-else-if="step === 3">
        <div class="ide-section">
          <div class="ide-sec-title">插件页面与界面卡片（最多 {{ limits.cards_max || 20 }} 张）</div>
          <div class="form-grid">
            <el-form-item label="页面标题">
              <el-input v-model="form.ui.title" placeholder="留空使用插件名称" />
            </el-form-item>
            <el-form-item label="页面分类">
              <el-input v-model="form.ui.category" placeholder="工具" />
            </el-form-item>
            <el-form-item label="排序权重">
              <el-input-number v-model="form.ui.order" :min="0" :max="100000" :step="10"
                               controls-position="right" class="w-full" />
            </el-form-item>
            <el-form-item label="页签 ID">
              <el-input v-model="form.ui.nav_id" placeholder="main（小写字母开头，a-z0-9-）" />
            </el-form-item>
            <el-form-item label="页签名称">
              <el-input v-model="form.ui.nav_label" placeholder="功能" />
            </el-form-item>
          </div>
          <div class="ide-sec-row">
            <span class="muted">卡片类型：表 / 表单 / 键值信息 / 文本 / 动作组 / 文件管理 / 控制台；数据绑定必须引用上一步的操作名</span>
            <el-button size="small" type="primary" plain :disabled="form.ui.cards.length >= (limits.cards_max || 20)"
                       @click="addCard">添加卡片</el-button>
          </div>
          <el-card v-for="(card, ci) in form.ui.cards" :key="ci" shadow="never" class="op-card">
            <template #header>
              <div class="ide-unit-head">
                <span>卡片 {{ ci + 1 }} · {{ card.title || card.id || '未命名' }}</span>
                <el-button link type="danger" size="small" :disabled="form.ui.cards.length <= 1"
                           @click="removeCard(ci)">删除</el-button>
              </div>
            </template>
            <div class="form-grid">
              <el-form-item label="卡片 ID">
                <el-input v-model="card.id" placeholder="summary（小写字母开头，a-z0-9-）" />
              </el-form-item>
              <el-form-item label="卡片类型">
                <el-select v-model="card.type" class="w-full" @change="onCardTypeChange(card)">
                  <el-option v-for="ct in cardTypes" :key="ct.type" :label="ct.name + '（' + ct.type + '）'" :value="ct.type" />
                </el-select>
              </el-form-item>
              <el-form-item label="标题">
                <el-input v-model="card.title" placeholder="卡片标题" />
              </el-form-item>
              <el-form-item label="副标题">
                <el-input v-model="card.sub" placeholder="可选说明" />
              </el-form-item>
              <el-form-item label="宽度">
                <el-select v-model="card.span" class="w-full">
                  <el-option label="半宽（span=1）" :value="1" />
                  <el-option label="整宽（span=2）" :value="2" />
                </el-select>
              </el-form-item>
              <el-form-item label="刷新间隔（ms）">
                <el-input-number v-model="card.refresh_ms" :min="0" :max="60000" :step="1000"
                                 controls-position="right" class="w-full" />
                <div class="field-hint">0 = 不轮询；非 0 需在 1000-60000 之间</div>
              </el-form-item>
              <el-form-item label="区域（region）">
                <el-select v-model="card.region" clearable placeholder="默认 main" class="w-full">
                  <el-option label="主区（main）" value="main" />
                  <el-option label="顶部（top）" value="top" />
                  <el-option label="侧栏（side）" value="side" />
                  <el-option label="底栏（bar）" value="bar" />
                </el-select>
              </el-form-item>
              <el-form-item label="不随页面刷新（no_refresh）">
                <el-switch v-model="card.no_refresh" />
              </el-form-item>
            </div>

            <!-- kv -->
            <template v-if="card.type === 'kv'">
              <div class="form-grid">
                <el-form-item label="绑定读取操作（load）">
                  <el-select v-model="card.load" filterable placeholder="选择操作" class="w-full">
                    <el-option v-for="o in opOptions" :key="o.value" :label="o.label" :value="o.value" />
                  </el-select>
                </el-form-item>
                <el-form-item label="列数">
                  <el-input-number v-model="card.columns" :min="1" :max="4" controls-position="right" class="w-full" />
                </el-form-item>
              </div>
              <div class="sub-list">
                <div class="sub-head">
                  <span>展示项（{{ card.items.length }}）</span>
                  <el-button size="small" link type="primary" @click="addKvItem(card)">添加展示项</el-button>
                </div>
                <div v-for="(it, ii) in card.items" :key="ii" class="sub-row">
                  <el-input v-model="it.label" placeholder="显示名" />
                  <el-input v-model="it.key" placeholder="结果字段 key" />
                  <el-select v-model="it.format" clearable placeholder="格式" class="w140">
                    <el-option v-for="f in FORMATS" :key="f" :label="f" :value="f" />
                  </el-select>
                  <span class="sub-spacer" />
                  <el-button link type="danger" @click="card.items.splice(ii, 1)">删除</el-button>
                </div>
              </div>
            </template>

            <!-- form -->
            <template v-else-if="card.type === 'form'">
              <div class="form-grid">
                <el-form-item label="提交操作（submit）">
                  <el-select v-model="card.submit" filterable placeholder="选择操作" class="w-full">
                    <el-option v-for="o in opOptions" :key="o.value" :label="o.label" :value="o.value" />
                  </el-select>
                </el-form-item>
                <el-form-item label="提交按钮文案">
                  <el-input v-model="card.submit_text" placeholder="执行" />
                </el-form-item>
                <el-form-item label="结果标题">
                  <el-input v-model="card.result_title" placeholder="执行结果" />
                </el-form-item>
                <el-form-item label="显示结果">
                  <el-switch v-model="card.show_result" />
                </el-form-item>
                <el-form-item label="提交前确认提示">
                  <el-input v-model="card.confirm" placeholder="留空不确认" />
                </el-form-item>
                <el-form-item label="展示方式（display）">
                  <el-select v-model="card.display" class="w-full">
                    <el-option label="内联（inline）" value="inline" />
                    <el-option label="抽屉（drawer）" value="drawer" />
                  </el-select>
                </el-form-item>
                <el-form-item label="触发按钮文案（trigger）">
                  <el-input v-model="card.trigger" placeholder="留空直接显示表单" />
                </el-form-item>
              </div>
              <div class="sub-list">
                <div class="sub-head">
                  <span>表单字段（{{ card.fields.length }}）</span>
                  <el-button size="small" link type="primary" @click="addFormField(card)">添加字段</el-button>
                </div>
                <div v-for="(f, fi) in card.fields" :key="fi" class="field-row">
                  <div class="sub-row">
                    <el-input v-model="f.key" placeholder="字段 key" />
                    <el-input v-model="f.label" placeholder="显示名" />
                    <el-select v-model="f.type" class="w120">
                      <el-option v-for="t in FIELD_TYPES" :key="t" :label="t" :value="t" />
                    </el-select>
                    <el-switch v-model="f.required" active-text="必填" />
                    <el-input v-model="f.placeholder" placeholder="placeholder" />
                    <el-button link type="danger" @click="card.fields.splice(fi, 1)">删除</el-button>
                  </div>
                  <div class="sub-row">
                    <el-input v-model="f.hint" placeholder="字段提示 hint" />
                    <el-input v-if="f.type === 'select' || f.type === 'radio'" v-model="f.optionsText"
                              placeholder="选项：value 或 label=value，多个用逗号分隔" />
                  </div>
                </div>
              </div>
            </template>

            <!-- table -->
            <template v-else-if="card.type === 'table'">
              <div class="form-grid">
                <el-form-item label="绑定读取操作（load）">
                  <el-select v-model="card.load" filterable placeholder="选择操作" class="w-full">
                    <el-option v-for="o in opOptions" :key="o.value" :label="o.label" :value="o.value" />
                  </el-select>
                </el-form-item>
                <el-form-item label="数据路径（data_path）">
                  <el-input v-model="card.data_path" placeholder="rows" />
                </el-form-item>
                <el-form-item label="空数据文案">
                  <el-input v-model="card.empty" placeholder="没有可显示的数据" />
                </el-form-item>
                <el-form-item label="行选择">
                  <el-select v-model="card.select" clearable placeholder="不启用行选择" class="w-full">
                    <el-option label="单选（single）" value="single" />
                    <el-option label="多选（multi）" value="multi" />
                  </el-select>
                </el-form-item>
                <el-form-item label="行唯一键（select_key）">
                  <el-input v-model="card.select_key" placeholder="行数据字段，如 mount" />
                </el-form-item>
                <el-form-item label="默认选中首行">
                  <el-switch v-model="card.auto_select" />
                </el-form-item>
              </div>
              <div class="sub-list">
                <div class="sub-head">
                  <span>列配置（{{ (card.columns || []).length }}，表格固定每页 10 行）</span>
                  <el-button size="small" link type="primary" @click="addTableColumn(card)">添加列</el-button>
                </div>
                <div v-for="(col, coli) in card.columns" :key="coli" class="field-row">
                  <div class="sub-row">
                    <el-input v-model="col.key" placeholder="列 key" />
                    <el-input v-model="col.label" placeholder="列名" />
                    <el-select v-model="col.format" clearable placeholder="格式" class="w140">
                      <el-option v-for="f in FORMATS" :key="f" :label="f" :value="f" />
                    </el-select>
                    <span class="sub-spacer" />
                    <el-button link type="danger" @click="card.columns.splice(coli, 1)">删除</el-button>
                  </div>
                  <div class="sub-row">
                    <el-input v-model="col.min_width" placeholder="px" class="col-num">
                      <template #prepend>最小宽</template>
                    </el-input>
                    <el-input v-model="col.width" placeholder="px" class="col-num">
                      <template #prepend>固定宽</template>
                    </el-input>
                    <el-input v-model="col.warn_at" placeholder="%" class="col-num">
                      <template #prepend>警告</template>
                    </el-input>
                    <el-input v-model="col.danger_at" placeholder="%" class="col-num">
                      <template #prepend>危险</template>
                    </el-input>
                  </div>
                </div>
              </div>
            </template>

            <!-- text -->
            <template v-else-if="card.type === 'text'">
              <div class="form-grid">
                <el-form-item label="绑定读取操作（load）">
                  <el-select v-model="card.load" filterable placeholder="选择操作" class="w-full">
                    <el-option v-for="o in opOptions" :key="o.value" :label="o.label" :value="o.value" />
                  </el-select>
                </el-form-item>
                <el-form-item label="文本字段 key">
                  <el-input v-model="card.key" placeholder="text" />
                </el-form-item>
                <el-form-item label="等宽文本">
                  <el-switch v-model="card.plain" />
                </el-form-item>
                <el-form-item label="空内容隐藏">
                  <el-switch v-model="card.hide_when_empty" />
                </el-form-item>
              </div>
            </template>

            <!-- actions -->
            <template v-else-if="card.type === 'actions'">
              <div class="sub-list">
                <div class="sub-head">
                  <span>动作按钮（{{ card.items.length }}）</span>
                  <el-button size="small" link type="primary" @click="addActionItem(card)">添加动作</el-button>
                </div>
                <div v-for="(it, ii) in card.items" :key="ii" class="sub-row">
                  <el-input v-model="it.label" placeholder="按钮文案" />
                  <el-select v-model="it.op" filterable placeholder="选择操作" class="w220">
                    <el-option v-for="o in opOptions" :key="o.value" :label="o.label" :value="o.value" />
                  </el-select>
                  <el-input v-model="it.confirm" placeholder="确认提示（可选）" />
                  <el-button link type="danger" @click="card.items.splice(ii, 1)">删除</el-button>
                </div>
              </div>
            </template>
            <!-- fs -->
            <template v-else-if="card.type === 'fs'">
              <div class="form-grid">
                <el-form-item label="路径来源字段（path_from_sel）">
                  <el-input v-model="card.path_from_sel" placeholder="表格选中行的字段，如 mount；留空用默认目录" />
                  <div class="field-hint">文件管理由宿主复用设备「文件」页签的 FileManagerCard，不需要绑定 op；配合上方表格的 select/select_key 切换根目录</div>
                </el-form-item>
              </div>
            </template>

            <!-- console -->
            <template v-else-if="card.type === 'console'">
              <div class="form-grid">
                <el-form-item label="刷新读取操作（load）">
                  <el-select v-model="card.load" filterable clearable placeholder="可选，绑定只读 op" class="w-full">
                    <el-option v-for="o in opOptions" :key="o.value" :label="o.label" :value="o.value" />
                  </el-select>
                </el-form-item>
                <el-form-item label="执行操作（submit）">
                  <el-select v-model="card.submit" filterable clearable placeholder="可选，绑定执行 op" class="w-full">
                    <el-option v-for="o in opOptions" :key="o.value" :label="o.label" :value="o.value" />
                  </el-select>
                </el-form-item>
                <el-form-item label="执行按钮文案">
                  <el-input v-model="card.submit_text" placeholder="执行" />
                </el-form-item>
                <el-form-item label="结果文本路径（result_path）">
                  <el-input v-model="card.result_path" placeholder="text" />
                </el-form-item>
                <el-form-item label="结果标题">
                  <el-input v-model="card.result_title" placeholder="执行结果" />
                </el-form-item>
                <el-form-item label="空输出文案">
                  <el-input v-model="card.empty" placeholder="没有输出" />
                </el-form-item>
              </div>
              <div class="sub-list">
                <div class="sub-head">
                  <span>控制台字段（{{ (card.fields || []).length }}，可留空）</span>
                  <el-button size="small" link type="primary" @click="addFormField(card)">添加字段</el-button>
                </div>
                <div v-for="(f, fi) in card.fields" :key="fi" class="field-row">
                  <div class="sub-row">
                    <el-input v-model="f.key" placeholder="字段 key" />
                    <el-input v-model="f.label" placeholder="显示名" />
                    <el-select v-model="f.type" class="w120">
                      <el-option v-for="t in FIELD_TYPES" :key="t" :label="t" :value="t" />
                    </el-select>
                    <el-switch v-model="f.required" active-text="必填" />
                    <el-input v-model="f.placeholder" placeholder="placeholder" />
                    <el-button link type="danger" @click="card.fields.splice(fi, 1)">删除</el-button>
                  </div>
                  <div class="sub-row">
                    <el-input v-model="f.hint" placeholder="字段提示 hint" />
                    <el-input v-if="f.type === 'select' || f.type === 'radio'" v-model="f.optionsText"
                              placeholder="选项：value 或 label=value，多个用逗号分隔" />
                  </div>
                </div>
              </div>
            </template>

          </el-card>
        </div>
      </template>

      <!-- 5. 生成与下载 -->
      <template v-else>
        <div class="ide-section">
          <div class="ide-sec-row">
            <div class="ide-sec-title">实现源码（可选）</div>
            <el-button size="small" type="primary" plain :loading="analyzing" :disabled="analyzing"
                       @click="loadSkeleton">载入当前骨架</el-button>
          </div>
          <div class="field-hint">
            留空时后端生成 ABI 3 C++ 骨架（每个 op 为未实现占位）；要交付可运行插件，在这里粘贴或编写完整实现，
            也可以先点「载入当前骨架」再补充业务逻辑。下载包中的插件 C++ 源码会使用这份实现。
          </div>
          <el-input v-model="form.sourceCode" type="textarea" :rows="isPhone ? 10 : 16"
                    spellcheck="false" class="ide-source-edit"
                    placeholder="留空使用后端骨架；也可以先点「载入当前骨架」再编辑" />
          <div v-if="form.sourceCode" class="field-hint">
            已填写 {{ form.sourceCode.length }} 字符，将写入项目包 plugins/{{ form.kind }}/{{ form.plugin.id || 'id' }}/{{ form.plugin.id || 'id' }}.cpp
          </div>
        </div>
        <div class="ide-section">
          <div class="ide-sec-title">验证规划与说明</div>
          <div class="form-grid">
            <el-form-item label="验证备注" class="form-span">
              <el-input v-model="form.verification.notes" type="textarea" :rows="2"
                        placeholder="额外验证说明（下载包内 docs/04-verification.md 也会生成完整计划）" />
            </el-form-item>
          </div>
          <div class="sub-list">
            <div class="sub-head">
              <span>验证场景（{{ form.verification.scenarios.length }} / 20）</span>
              <el-button size="small" link type="primary" @click="addScenario">添加场景</el-button>
            </div>
            <div v-for="(sc, si) in form.verification.scenarios" :key="si" class="field-row">
              <div class="sub-row">
                <el-input v-model="sc.name" placeholder="场景名称" />
                <el-input v-model="sc.expected" placeholder="预期结果" />
                <span class="sub-spacer" />
                <el-button link type="danger" @click="form.verification.scenarios.splice(si, 1)">删除</el-button>
              </div>
              <div class="sub-row">
                <el-select v-model="sc.steps" multiple filterable allow-create default-first-option
                           placeholder="输入步骤后回车" class="w-full" />
              </div>
            </div>
          </div>
        </div>

        <div class="ide-sec-row preview-head">
          <div class="ide-sec-title">生成预览与下载</div>
          <el-button type="primary" :loading="analyzing" @click="analyze(true)">生成预览</el-button>
        </div>
        <AsyncState :loading="analyzing" :empty="!preview" empty-text="填写完表单后点击「生成预览」"
                    empty-hint="将生成需求分析、功能模型、设计方案、验证规划、模板源码和脚本" :rows="4">
          <template v-if="preview">
            <el-descriptions :column="isPhone ? 1 : 3" border size="small" class="preview-desc">
              <el-descriptions-item label="插件 ID">{{ preview.analysis.summary.plugin_id }}</el-descriptions-item>
              <el-descriptions-item label="宿主">{{ preview.analysis.summary.host }}</el-descriptions-item>
              <el-descriptions-item label="风险等级">
                <el-tag :type="riskType(preview.analysis.summary.risk)">{{ preview.analysis.summary.risk_label }}</el-tag>
              </el-descriptions-item>
              <el-descriptions-item label="操作统计">
                读 {{ (preview.analysis.summary.read_ops || []).length }} / 写 {{ (preview.analysis.summary.write_ops || []).length }}
              </el-descriptions-item>
              <el-descriptions-item label="界面卡片">{{ preview.analysis.summary.cards_count }} 张</el-descriptions-item>
              <el-descriptions-item label="版本 / 架构">
                {{ preview.analysis.summary.version }} · {{ preview.analysis.summary.arch }}
              </el-descriptions-item>
            </el-descriptions>

            <el-alert v-for="w in (preview.analysis.warnings || [])" :key="w" type="warning"
                      :title="w" :closable="false" show-icon class="ide-alert" />

            <el-collapse v-model="detailPanels" class="ide-collapse">
              <el-collapse-item title="权限、数据流与实现验证清单" name="analysis">
                <div class="analysis-block">
                  <div class="analysis-title">权限矩阵</div>
                  <el-descriptions :column="1" border size="small">
                    <el-descriptions-item v-for="(p, pi) in (preview.analysis.permissions || [])" :key="pi"
                                           :label="p.stage">
                      <div>{{ p.permission }}</div>
                      <div class="muted">{{ p.note }}</div>
                    </el-descriptions-item>
                  </el-descriptions>
                  <div class="analysis-title">数据流</div>
                  <ul class="analysis-list">
                    <li v-for="(line, li) in (preview.analysis.data_flow || [])" :key="li">{{ line }}</li>
                  </ul>
                  <div class="analysis-title">验证清单</div>
                  <ul class="analysis-list">
                    <li v-for="(line, li) in (preview.analysis.checklist || [])" :key="li">{{ line }}</li>
                  </ul>
                </div>
              </el-collapse-item>
              <el-collapse-item v-for="f in preview.files" :key="f.path" :name="f.path">
                <template #title>
                  <span class="file-title"><span class="mono">{{ f.path }}</span>
                    <el-tag size="small" class="ide-tag">{{ f.lang || 'text' }}</el-tag>
                  </span>
                </template>
                <pre class="ide-code">{{ f.content }}</pre>
              </el-collapse-item>
            </el-collapse>
          </template>
        </AsyncState>
      </template>
      </el-form>
      <template #footer>
        <div class="ide-actions">
          <el-button :disabled="step === 0" @click="step = Math.max(0, step - 1)">上一步</el-button>
          <span class="muted">步骤 {{ step + 1 }} / {{ STEPS.length }}</span>
          <span class="spacer" />
          <el-button :loading="analyzing" @click="analyze(true)">生成预览</el-button>
          <el-button v-if="step < STEPS.length - 1" type="primary" @click="nextStep">下一步</el-button>
          <el-button v-else type="primary" :loading="downloading" :disabled="!projectId" @click="downloadProject">
            下载项目包
          </el-button>
        </div>
        <div v-if="step === STEPS.length - 1 && !projectId" class="muted ide-download-hint">
          请先点击右上角「保存草稿」，保存后即可下载 tar.gz 项目包。
        </div>
      </template>
    </el-drawer>

    <!-- 项目草稿列表 -->
    <el-drawer v-model="projects.open" title="插件 IDE 项目" :size="isPhone ? '100%' : '780px'">
      <div class="proj-bar">
        <el-input v-model="projects.q" clearable placeholder="搜索项目名 / 插件 ID" class="proj-search"
                  @keyup.enter="searchProjects" />
        <el-select v-model="projects.kind" clearable placeholder="宿主类型" class="proj-kind"
                   @change="searchProjects">
          <el-option label="Agent" value="agent" />
          <el-option label="Relay" value="relay" />
          <el-option label="Client" value="client" />
        </el-select>
        <el-button @click="searchProjects">查询</el-button>
      </div>
      <AsyncState :loading="projects.loading" :error="projects.error"
                  :empty="!projects.items.length" empty-text="还没有保存的 IDE 项目" retryable
                  @retry="loadProjects">
        <el-table :data="projects.items" size="small" class="proj-table">
          <el-table-column label="项目名" min-width="130" prop="project_name" show-overflow-tooltip />
          <el-table-column label="插件" min-width="130" show-overflow-tooltip>
            <template #default="{ row }">
              <span class="mono">{{ row.plugin_id }}</span>
            </template>
          </el-table-column>
          <el-table-column label="宿主" width="80" prop="kind" />
          <el-table-column label="所有者" width="100" prop="owner_username" show-overflow-tooltip />
          <el-table-column label="更新时间" width="140">
            <template #default="{ row }">{{ fmtTime(row.updated_ms) }}</template>
          </el-table-column>
          <el-table-column label="操作" :width="isPhone ? 220 : 240">
            <template #default="{ row }">
              <el-button link type="primary" size="small" @click="openProject(row.id)">载入</el-button>
              <el-button link type="primary" size="small" @click="openProjectHistory(row)">历史</el-button>
              <el-button link type="primary" size="small" @click="downloadById(row.id)">下载</el-button>
              <el-button link type="danger" size="small" :disabled="!canWrite" @click="removeProject(row)">删除</el-button>
            </template>
          </el-table-column>
        </el-table>
        <div class="list-pager">
          <el-pagination :current-page="projects.page" :page-size="projects.pageSize"
                         :total="projects.total" layout="prev, pager, next, total" background
                         @current-change="onProjectPage" />
        </div>
      </AsyncState>
    </el-drawer>

    <!-- 开发历史与回放 -->
    <el-drawer v-model="history.open" :title="historyTitle" :size="isPhone ? '100%' : '860px'"
               :modal="false" @closed="onHistoryClosed">
      <div class="hist-wrap">
        <el-descriptions :column="isPhone ? 1 : 3" border size="small" class="hist-summary">
          <el-descriptions-item label="项目">{{ history.projectName || ('#' + history.projectId) }}</el-descriptions-item>
          <el-descriptions-item label="事件 / 快照">{{ history.total }} / {{ history.snapshotCount }}</el-descriptions-item>
          <el-descriptions-item label="最近记录">{{ historyLastText }}</el-descriptions-item>
        </el-descriptions>

        <div class="hist-replay-bar">
          <el-button type="primary" size="small" :loading="replay.loading" @click="beginReplay(true, 0)">从头回放</el-button>
          <el-button size="small" :disabled="!replay.active || replay.index <= 0" @click="replayStep(-1)">上一步</el-button>
          <el-button size="small" :disabled="!replay.active" @click="toggleReplayPlay">{{ replay.playing ? '暂停' : '播放' }}</el-button>
          <el-button size="small" :disabled="!replay.active || replay.index >= replay.total - 1" @click="replayStep(1)">下一步</el-button>
          <el-select v-model="replay.speed" size="small" class="hist-speed" @change="onReplaySpeedChange">
            <el-option v-for="sp in REPLAY_SPEEDS" :key="sp" :label="sp + 'x'" :value="sp" />
          </el-select>
          <el-button v-if="replay.active" size="small" @click="stopReplay">退出回放</el-button>
          <span class="muted hist-replay-status">
            {{ replay.active ? ('第 ' + (replay.index + 1) + ' / ' + replay.total + ' 步') : ('共 ' + history.total + ' 步') }}
          </span>
        </div>

        <div class="hist-toolbar">
          <el-segmented v-model="history.order" :options="historyOrderOptions" size="small" @change="onHistoryOrderChange" />
          <span class="muted">点击记录查看操作细节与字段差异；回放会把该步方案回填到表单</span>
        </div>

        <AsyncState :loading="history.loading" :error="history.error" :empty="!history.items.length"
                    empty-text="还没有开发历史记录" retryable @retry="loadHistory()">
          <el-table :data="history.items" size="small" class="hist-table" :row-class-name="historyRowClass"
                    @row-click="selectHistoryRow">
            <el-table-column label="步序" width="64" prop="seq" />
            <el-table-column v-if="!isPhone" label="时间" width="130">
              <template #default="{ row }">{{ fmtTime(row.ts_ms) }}</template>
            </el-table-column>
            <el-table-column label="操作" min-width="190">
              <template #default="{ row }">
                <div class="hist-op">
                  <span class="hist-title">{{ row.title || row.kind }}</span>
                  <span class="hist-tags">
                    <el-tag size="small" effect="plain">{{ row.kind }}</el-tag>
                    <el-tag size="small" type="info" effect="plain">{{ row.source }}</el-tag>
                  </span>
                </div>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="变更" width="88">
              <template #default="{ row }">
                <span v-if="(row.diff || []).length">{{ row.diff.length }} 处</span>
                <span v-else-if="row.has_snapshot" class="muted">快照</span>
                <span v-else class="muted">—</span>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="步骤" width="76">
              <template #default="{ row }">第 {{ row.step + 1 }} 步</template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="操作人" width="100" prop="actor" show-overflow-tooltip />
          </el-table>
          <div class="list-pager">
            <el-pagination :current-page="history.page" :page-size="history.pageSize"
                           :total="history.total" layout="prev, pager, next, total" background
                           @current-change="onHistoryPage" />
          </div>
        </AsyncState>

        <el-card v-if="history.selectedId" shadow="never" class="hist-detail">
          <template #header>
            <div class="ide-card-head">
              <span>事件详情 #{{ history.detail ? history.detail.seq : '' }}</span>
              <span class="muted">{{ history.detail ? (history.detail.title || history.detail.kind) : '' }}</span>
            </div>
          </template>
          <div v-if="history.detailLoading" class="muted">加载详情…</div>
          <template v-else-if="history.detail">
            <el-descriptions :column="isPhone ? 1 : 2" border size="small" class="hist-desc">
              <el-descriptions-item label="时间">{{ fmtTime(history.detail.ts_ms) }}</el-descriptions-item>
              <el-descriptions-item label="操作人">{{ history.detail.actor || '—' }}</el-descriptions-item>
              <el-descriptions-item label="来源 / 类型">{{ history.detail.source }} · {{ history.detail.kind }}</el-descriptions-item>
              <el-descriptions-item label="步骤">第 {{ (history.detail.step || 0) + 1 }} 步</el-descriptions-item>
              <el-descriptions-item label="快照来源">
                {{ history.detail.snapshot ? ('第 ' + (history.detail.snapshot_seq || history.detail.seq) + ' 步快照') : '无快照' }}
              </el-descriptions-item>
            </el-descriptions>

            <template v-if="histDetailItems.length">
              <div class="hist-sub-title">操作细节</div>
              <el-descriptions :column="1" border size="small" class="hist-desc">
                <el-descriptions-item v-for="it in histDetailItems" :key="it.key" :label="it.label">
                  <template v-if="it.list">
                    <div v-for="(line, li) in it.list" :key="li" class="hist-line">· {{ line }}</div>
                  </template>
                  <template v-else>{{ it.text }}</template>
                </el-descriptions-item>
              </el-descriptions>
            </template>

            <div class="hist-sub-title">字段差异（{{ (history.detail.diff || []).length }} 处）</div>
            <div v-if="!(history.detail.diff || []).length" class="muted">该步骤没有字段变更（操作记录或重复保存）</div>
            <div v-else class="hist-diff-list">
              <div v-for="(c, i) in history.detail.diff" :key="i" class="hist-diff-row">
                <div class="hist-diff-head">
                  <el-tag size="small" :type="diffTagType(c.op)" effect="plain">{{ diffOpText(c.op) }}</el-tag>
                  <span class="mono hist-diff-path">{{ c.path }}</span>
                </div>
                <div class="hist-diff-val">
                  <span v-if="c.op !== 'add'" class="hist-before">{{ diffText(c.before) }}</span>
                  <span v-if="c.op === 'set'" class="hist-arrow">→</span>
                  <span v-if="c.op !== 'remove'" class="hist-after">{{ diffText(c.after) }}</span>
                </div>
              </div>
            </div>

            <div class="hist-detail-actions">
              <el-button type="primary" size="small" :disabled="!history.detail.snapshot" @click="loadStepToForm">载入此步到表单</el-button>
              <el-button size="small" :loading="replay.loading" @click="beginReplay(true, history.detail.seq)">从这一步回放</el-button>
            </div>
            <el-collapse v-if="history.detail.snapshot" v-model="history.snapshotPanels" class="ide-collapse">
              <el-collapse-item title="查看该步完整方案快照（JSON）" name="snapshot">
                <pre class="ide-code hist-snapshot">{{ JSON.stringify(history.detail.snapshot, null, 2) }}</pre>
              </el-collapse-item>
            </el-collapse>
          </template>
        </el-card>
      </div>
    </el-drawer>

    <!-- 提示词库：版本、激活、AI 提炼与运行统计 -->
    <el-drawer v-model="prompts.open" title="插件 IDE 提示词库" :size="isPhone ? '100%' : '980px'">
      <div class="prompt-wrap">
        <el-alert v-if="!canWrite" type="info" :closable="false" show-icon
                  title="当前账号没有 plugin.publish / plugin.write 权限：可以查看提示词与运行记录，不能新建、编辑、激活或删除" />
        <el-tabs v-model="prompts.tab" @tab-change="onPromptTabChange">
          <el-tab-pane label="提示词版本" name="list">
            <div class="prompt-bar">
              <el-select v-model="prompts.stage" clearable placeholder="全部阶段" class="prompt-stage"
                         @change="searchPrompts">
                <el-option v-for="s in promptStageOptions" :key="s.key"
                           :label="s.label + '（' + s.key + '）'" :value="s.key" />
              </el-select>
              <el-select v-model="prompts.status" clearable placeholder="全部状态" class="prompt-status"
                         @change="searchPrompts">
                <el-option label="生效" value="active" />
                <el-option label="草稿" value="draft" />
                <el-option label="已归档" value="archived" />
              </el-select>
              <el-button @click="loadPrompts">刷新</el-button>
              <span class="spacer" />
              <el-button type="primary" :disabled="!canWrite" @click="newPrompt">新建提示词</el-button>
            </div>
            <AsyncState :loading="prompts.loading" :error="prompts.error"
                        :empty="!prompts.items.length" empty-text="暂无提示词版本" retryable
                        @retry="loadPrompts">
              <el-table :data="prompts.items" size="small" class="prompt-table">
                <el-table-column label="阶段" :width="isPhone ? 88 : 110">
                  <template #default="{ row }">
                    <el-tag size="small" effect="plain">{{ stageLabel(row.stage) }}</el-tag>
                  </template>
                </el-table-column>
                <el-table-column label="名称 / 版本" :min-width="isPhone ? 100 : 130" show-overflow-tooltip>
                  <template #default="{ row }">
                    <span>{{ row.name || row.stage }}</span>
                    <span class="muted"> · v{{ row.version }}</span>
                    <div v-if="isPhone">
                      <el-tag size="small" :type="promptStatusType(row.status)">
                        {{ promptStatusText(row.status) }}
                      </el-tag>
                    </div>
                  </template>
                </el-table-column>
                <el-table-column v-if="!isPhone" label="状态" width="82">
                  <template #default="{ row }">
                    <el-tag size="small" :type="promptStatusType(row.status)">
                      {{ promptStatusText(row.status) }}
                    </el-tag>
                  </template>
                </el-table-column>
                <el-table-column v-if="!isPhone" label="来源" width="76" prop="source" />
                <el-table-column v-if="!isPhone" label="使用统计" width="140">
                  <template #default="{ row }">
                    <div class="prompt-stat">用 {{ row.use_count }} / 成 {{ row.success_count }} / 败 {{ row.fail_count }}</div>
                    <div class="muted">平均 {{ row.avg_ms || 0 }} ms</div>
                  </template>
                </el-table-column>
                <el-table-column v-if="!isPhone" label="更新时间" width="140">
                  <template #default="{ row }">{{ fmtTime(row.updated_ms) }}</template>
                </el-table-column>
                <el-table-column label="操作" :width="isPhone ? 156 : 240">
                  <template #default="{ row }">
                    <div class="prompt-ops">
                      <el-button link type="primary" size="small" @click="editPrompt(row)">编辑</el-button>
                      <el-button link type="primary" size="small" :disabled="!canWrite || row.status === 'active'"
                                 @click="activatePrompt(row)">激活</el-button>
                      <el-button link type="primary" size="small" @click="openPromptIterate(row)">AI 提炼</el-button>
                      <el-button link type="danger" size="small" :disabled="!canWrite || row.status === 'active'"
                                 @click="deletePrompt(row)">删除</el-button>
                    </div>
                  </template>
                </el-table-column>
              </el-table>
              <div class="list-pager">
                <el-pagination :current-page="prompts.page" :page-size="prompts.pageSize"
                               :total="prompts.total" layout="prev, pager, next, total" background
                               @current-change="onPromptPage" />
              </div>
            </AsyncState>
          </el-tab-pane>
          <el-tab-pane label="运行记录" name="runs">
            <div class="prompt-bar">
              <el-select v-model="prompts.runs.stage" clearable placeholder="全部阶段" class="prompt-stage"
                         @change="searchPromptRuns">
                <el-option v-for="s in promptStageOptions" :key="s.key"
                           :label="s.label + '（' + s.key + '）'" :value="s.key" />
              </el-select>
              <el-button @click="loadPromptRuns">刷新</el-button>
              <span class="muted">记录每次阶段提示词的调用结果、模型与目标设备，供 AI 提炼下一版提示词参考</span>
            </div>
            <AsyncState :loading="prompts.runs.loading" :error="prompts.runs.error"
                        :empty="!prompts.runs.items.length" empty-text="暂无运行记录" retryable
                        @retry="loadPromptRuns">
              <el-table :data="prompts.runs.items" size="small" class="prompt-table">
                <el-table-column label="时间" :width="isPhone ? 92 : 140">
                  <template #default="{ row }">{{ isPhone ? fmtShortTime(row.created_ms) : fmtTime(row.created_ms) }}</template>
                </el-table-column>
                <el-table-column label="阶段" :width="isPhone ? 92 : 100">
                  <template #default="{ row }">
                    <el-tag size="small" effect="plain">{{ stageLabel(row.stage) }}</el-tag>
                    <div v-if="isPhone" class="mono muted">#{{ row.prompt_id }} v{{ row.prompt_version }}</div>
                  </template>
                </el-table-column>
                <el-table-column v-if="!isPhone" label="提示词" width="96">
                  <template #default="{ row }">
                    <span class="mono">#{{ row.prompt_id }} v{{ row.prompt_version }}</span>
                  </template>
                </el-table-column>
                <el-table-column v-if="!isPhone" label="模型" width="110" prop="model" show-overflow-tooltip />
                <el-table-column v-if="!isPhone" label="目标设备 / Agent" min-width="130">
                  <template #default="{ row }">
                    <span class="mono">{{ row.devid || 'relay' }}</span>
                    <span v-if="row.agent" class="muted"> / {{ row.agent }}</span>
                  </template>
                </el-table-column>
                <el-table-column label="结果" :width="isPhone ? 76 : 110">
                  <template #default="{ row }">
                    <el-tag size="small" :type="row.ok ? 'success' : 'danger'">{{ row.ok ? '成功' : '失败' }}</el-tag>
                    <span v-if="!isPhone" class="muted"> {{ row.duration_ms }} ms</span>
                  </template>
                </el-table-column>
                <el-table-column label="说明 / 错误" :min-width="isPhone ? 80 : 160" show-overflow-tooltip>
                  <template #default="{ row }">
                    <span v-if="row.error" class="pipe-error">{{ row.error }}</span>
                    <span v-else>{{ row.notes || '—' }}</span>
                  </template>
                </el-table-column>
                <el-table-column v-if="!isPhone" label="操作人" width="96" prop="created_by" show-overflow-tooltip />
              </el-table>
              <div class="list-pager">
                <el-pagination :current-page="prompts.runs.page" :page-size="prompts.runs.pageSize"
                               :total="prompts.runs.total" layout="prev, pager, next, total" background
                               @current-change="onPromptRunPage" />
              </div>
            </AsyncState>
          </el-tab-pane>
        </el-tabs>
      </div>
    </el-drawer>

    <el-dialog v-model="prompts.editor.open" :title="prompts.editor.id ? '编辑提示词' : '新建提示词'"
               :width="isPhone ? '96%' : '760px'" :top="isPhone ? '4vh' : '15vh'" append-to-body>
      <el-form label-position="top">
        <el-form-item label="阶段">
          <el-select v-model="prompts.editor.stage" :disabled="!!prompts.editor.id" class="w220">
            <el-option v-for="s in promptStageOptions" :key="s.key"
                       :label="s.label + '（' + s.key + '）'" :value="s.key" />
          </el-select>
        </el-form-item>
        <el-form-item label="名称">
          <el-input v-model="prompts.editor.name" maxlength="120" show-word-limit
                    placeholder="提示词名称，例如：generate 默认" />
        </el-form-item>
        <el-form-item label="说明">
          <el-input v-model="prompts.editor.description" maxlength="500" show-word-limit
                    placeholder="这版提示词的用途、改进点" />
        </el-form-item>
        <el-form-item label="状态">
          <el-select v-model="prompts.editor.status" class="w140">
            <el-option label="草稿" value="draft" />
            <el-option label="生效" value="active" />
            <el-option label="已归档" value="archived" />
          </el-select>
        </el-form-item>
        <el-form-item label="提示词内容">
          <el-input v-model="prompts.editor.content" type="textarea" :rows="isPhone ? 8 : 16" resize="vertical"
                    maxlength="65536" placeholder="支持 {{intent}} / {{error}} / {{kind}} / {{plugin_id}} / {{stage}} 变量" />
        </el-form-item>
        <el-alert v-if="prompts.editor.error" type="error" :title="prompts.editor.error" show-icon
                  :closable="false" />
      </el-form>
      <template #footer>
        <el-button @click="prompts.editor.open = false">取消</el-button>
        <el-button type="primary" :loading="prompts.editor.saving" :disabled="!canWrite"
                   @click="savePrompt">保存</el-button>
      </template>
    </el-dialog>

    <el-dialog v-model="prompts.iterate.open" title="AI 提炼提示词新版本"
               :width="isPhone ? '96%' : '680px'" append-to-body>
      <el-form label-position="top">
        <el-form-item label="阶段">
          <el-tag effect="plain">{{ stageLabel(prompts.iterate.stage) }}（{{ prompts.iterate.stage }}）</el-tag>
          <span class="muted iterate-hint">基于当前生效版本与最近运行统计生成新版本，默认保存为草稿</span>
        </el-form-item>
        <el-form-item label="提炼指导（可选）">
          <el-input v-model="prompts.iterate.guidance" type="textarea" :rows="3" resize="vertical"
                    maxlength="2000" show-word-limit
                    placeholder="例如：减少输出冗余，强调必须先读取宿主框架目录再写 ops；补充编译错误修复约束" />
        </el-form-item>
        <div class="pipeline-opts">
          <el-form-item label="参考最近运行条数">
            <el-input-number v-model="prompts.iterate.count" :min="1" :max="20" class="w140" />
          </el-form-item>
          <el-form-item label="生成后立即激活">
            <el-switch v-model="prompts.iterate.activate" :disabled="!canWrite" />
          </el-form-item>
        </div>
        <el-alert v-if="ideTarget.devid" type="info" :closable="false" show-icon
                  :title="'将使用目标设备 ' + ideTarget.devid + (ideTarget.agent ? ' / ' + ideTarget.agent : '') + ' 上的编程 Agent 执行提炼'" />
        <el-alert v-else type="info" :closable="false" show-icon
                  title="未选择目标设备：将使用 relay 的全局模型配置执行提炼" />
        <el-alert v-if="prompts.iterate.error" type="error" :title="prompts.iterate.error" show-icon
                  :closable="false" class="ide-ai-alert" />
      </el-form>
      <template #footer>
        <el-button @click="prompts.iterate.open = false">取消</el-button>
        <el-button type="primary" :loading="prompts.iterate.busy" :disabled="!canWrite"
                   @click="runPromptIterate">开始提炼</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { useRoute, useRouter } from 'vue-router'
import { Api } from '@/shared/api.js'
import { timeShort as fmtTime } from '@/shared/utils.js'
import { auth, can } from '@/shared/store.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { enabledCategories, enabledTypes, loadTaxonomy, taxonomy } from '@/shared/plugin-taxonomy.js'
import AsyncState from '@/components/AsyncState.vue'
import { useVisiblePoll } from '@/shared/useVisiblePoll.js'

const route = useRoute()
const router = useRouter()
const STEPS = ['宿主与元数据', '需求分析', '功能建模 ops', '界面建模', '生成与下载']
// 手机宽度下五步标题挤一行会逐字折行，用短标题
const STEP_SHORT = ['元数据', '需求', 'ops', '界面', '生成']
const ARCHS = ['all', 'x86_64', 'armv7l', 'aarch64']
const PARAM_TYPES = ['string', 'number', 'boolean', 'select', 'array', 'object']
const FIELD_TYPES = ['text', 'textarea', 'number', 'switch', 'select', 'radio', 'checkbox', 'date', 'time']
const FORMATS = ['mono', 'tag', 'bytes', 'kbytes', 'duration', 'bool', 'percent', 'progress', 'ms', 'time']
const FALLBACK_CARD_TYPES = [
  { type: 'kv', name: '键值信息' },
  { type: 'form', name: '表单' },
  { type: 'table', name: '列表' },
  { type: 'text', name: '文本输出' },
  { type: 'actions', name: '动作组' },
  { type: 'fs', name: '文件管理' },
  { type: 'console', name: '控制台' },
]
const { isPhone } = useBreakpoint()
const canWrite = computed(() => can('plugin.publish') || can('plugin.write'))

// ---- 宿主目录 ----
const hostsData = ref({ hosts: [], cards: [], limits: {} })
const hostsLoading = ref(false)
const hostsError = ref('')
const hosts = computed(() => (hostsData.value.hosts && hostsData.value.hosts.length ? hostsData.value.hosts : []))
const cardTypes = computed(() => (hostsData.value.cards && hostsData.value.cards.length ? hostsData.value.cards : FALLBACK_CARD_TYPES))
const limits = computed(() => hostsData.value.limits || {})
const typeOptions = computed(() => enabledTypes())
const categoryOptions = computed(() => enabledCategories(form.plugin.type))
const tagOptions = computed(() => (taxonomy.tags || []).map((t) => t.tag))
const opOptions = computed(() => form.ops.map((o) => ({
  label: o.name ? (o.title ? o.name + ' · ' + o.title : o.name) : '',
  value: o.name,
})).filter((o) => o.value))

async function loadHosts() {
  hostsLoading.value = true
  hostsError.value = ''
  try {
    const r = await Api.get('/api/v1/plugin-ide/hosts')
    if (!r || r.ok !== true || !r.data) throw new Error((r && r.error) || '加载宿主框架失败')
    hostsData.value = r.data
  } catch (e) {
    hostsError.value = e.message || String(e)
  } finally {
    hostsLoading.value = false
  }
}

function capabilityList(h) {
  const ab = h.abilities || {}
  return Object.keys(ab).map((k) => {
    const v = ab[k]
    if (typeof v === 'string') return { key: k, label: k + '：' + v, on: true }
    return { key: k, label: k + (v === true ? ' 支持' : ' 不支持'), on: v === true }
  })
}
function defaultsText(d) {
  if (!d) return '—'
  return 'arch=' + (d.arch || 'all') + ' · type=' + (d.type || 'tool') + ' · category=' + (d.category || 'other') +
    ' · order=' + (d.order || 100) + ' · host_min=' + (d.host_min || '1.6.220')
}

// ---- 表单模型 ----
function baseOp() {
  return {
    name: 'list_items', title: '列出条目', description: '读取当前插件的条目摘要',
    write: false, timeout_ms: 9000, params: [],
    returns: [{ key: 'items', type: 'array', desc: '条目列表' }],
  }
}
function baseCard() {
  return {
    id: 'summary', type: 'kv', title: '概览', sub: '', span: 2, refresh_ms: 0,
    load: 'list_items', columns: 2,
    items: [{ label: '名称', key: 'name', format: '' }],
    submit: '', submit_text: '执行', show_result: true, result_title: '执行结果', confirm: '',
    fields: [], data_path: 'rows',
    key: 'text', plain: true, hide_when_empty: true,
    path_from_sel: '', select: '', select_key: '', auto_select: false, hide_empty_columns: false,
    empty: '', result_path: '', display: 'inline', trigger: '', region: '', no_refresh: false,
    actions: [],
  }
}
function defaultPlugin(kind) {
  const h = hosts.value.find((x) => x.kind === kind)
  const d = (h && h.defaults) || { arch: 'all', type: 'tool', category: 'other', host_min: '1.6.220', order: 100 }
  return {
    id: '', name: '', version: '0.1.0', arch: d.arch || 'all', type: d.type || 'tool',
    category: d.category || 'other',
    description: '', publisher: '', license: 'BSD-3-Clause', host_min: d.host_min || '1.6.220',
    changelog: '首个版本：由插件 IDE 生成模板', default_enabled: false, tags: [], keywords: [],
  }
}
function defaultForm(kind) {
  const h = hosts.value.find((x) => x.kind === kind)
  const d = (h && h.defaults) || { order: 100 }
  return {
    kind,
    plugin: defaultPlugin(kind),
    requirements: {
      background: '', goal: '', users: '', inputs: '', outputs: '', non_goals: '',
      constraints: '', acceptance: '', scenarios: [],
    },
    capabilities: { root_call: false, background: false, persist_data: false, stream: false },
    ops: [baseOp()],
    ui: { order: d.order || 100, category: '工具', title: '', nav_id: 'main', nav_label: '功能', cards: [baseCard()] },
    verification: { notes: '', scenarios: [] },
    sourceCode: '',
  }
}

const form = reactive(defaultForm('agent'))
const conversationPageSize = 20
const conversation = reactive({ loading: false, sending: false, error: '', historyError: '', input: '', items: [], images: [], focus: false, specOpen: false, page: 1, total: 0, pending: null })
let conversationLoad = 0
let conversationDraft = 0
let conversationQueue = Promise.resolve()
const projectName = ref('')
const projectId = ref(0)
const step = ref(0)
const metaRef = ref(null)
const errorMsg = ref('')
const analyzing = ref(false)
const saving = ref(false)
const downloading = ref(false)
const preview = ref(null)
const detailPanels = ref([])
const hasDraft = computed(() => !!projectId.value || !!(form.plugin.id || '').trim() ||
  !!(form.plugin.name || '').trim() || form.ops.length > 1 || form.ui.cards.length > 1 ||
  !!(form.sourceCode || '').trim())

// ---- 设备编程 Agent 目标（经 rtunnel-agent 的 coding-agent 插件调用） ----
const ideTarget = reactive({
  loading: false, error: '', devices: [], agents: [], default_agent: '',
  devid: '', agent: '', model: '', mode: '', permission_mode: '',
})
const targetDrawerOpen = ref(false)
const selectedAgentInfo = computed(() =>
  ideTarget.agents.find((a) => a.agent === ideTarget.agent) || null)
let targetSaveChain = Promise.resolve()
let targetProbeSeq = 0
async function fetchSavedTarget() {
  try {
    const r = await Api.get('/api/v1/plugin-ide/target')
    if (!r || r.ok !== true) return null
    const d = r.data || {}
    if (!d.devid) return null
    return {
      devid: String(d.devid), agent: String(d.agent || ''), model: String(d.model || ''),
      mode: String(d.mode || ''), permission_mode: String(d.permission_mode || '')
    }
  } catch (e) { return null }
}
function saveTargetPrefs() {
  const body = {
    devid: ideTarget.devid || '',
    agent: ideTarget.devid ? (ideTarget.agent || '') : '',
    model: ideTarget.devid ? (ideTarget.model || '') : '',
    mode: ideTarget.devid ? (ideTarget.mode || '') : '',
    permission_mode: ideTarget.devid ? (ideTarget.permission_mode || '') : '',
  }
  targetSaveChain = targetSaveChain
    .then(() => Api.put('/api/v1/plugin-ide/target', body))
    .catch(() => {})
  return targetSaveChain
}
function openTargetDrawer() {
  if (!ideTarget.loading && !ideTarget.devices.length) loadIdeTargets(ideTarget.devid || '')
  targetDrawerOpen.value = true
}
function closeTargetDrawer() {
  saveTargetPrefs()
  targetDrawerOpen.value = false
}
function agentOptionLabel(ag) {
  const ver = ag.version || ag.installed_version || ''
  const def = ag.default || ag.agent === ideTarget.default_agent ? ' · 默认' : ''
  return ag.agent + (ver ? ' · ' + ver : '') + (ag.available ? '' : '（不可用）') + def
}
const modelPlaceholder = computed(() =>
  selectedAgentInfo.value && selectedAgentInfo.value.model
    ? '留空或清除则使用已配置模型：' + selectedAgentInfo.value.model
    : '留空使用 Agent 默认模型；可下拉选择或直接输入'
)
async function loadIdeTargets(devidArg) {
  const dv = typeof devidArg === 'string' ? devidArg : ideTarget.devid
  const seq = ++targetProbeSeq
  ideTarget.loading = true
  ideTarget.error = ''
  try {
    const qs = new URLSearchParams()
    if (dv) qs.set('devid', dv)
    const r = await Api.get('/api/v1/plugin-ide/targets' + (qs.toString() ? '?' + qs.toString() : ''))
    if (seq !== targetProbeSeq) return
    if (!r || r.ok !== true) throw new Error((r && r.error) || '加载设备与编程 Agent 失败')
    const d = r.data || {}
    const devices = d.devices || []
    ideTarget.devices = devices
    if (dv && !devices.some((x) => x && x.devid === dv)) {
      // 设备已不在当前账号授权范围内：清掉失效的本机保存目标
      ideTarget.devid = ''
      ideTarget.agents = []
      ideTarget.default_agent = ''
      ideTarget.agent = ''
      ideTarget.model = ''
      ideTarget.mode = ''
      ideTarget.permission_mode = ''
      ideTarget.error = ''
    } else if (dv) {
      ideTarget.devid = d.devid || dv
      ideTarget.agents = d.agents || []
      ideTarget.default_agent = d.default_agent || ''
      ideTarget.error = d.probe_error || ''
      if (!ideTarget.error && !ideTarget.agents.some((a) => a.agent === ideTarget.agent)) {
        const def = ideTarget.agents.find((a) => a.agent === ideTarget.default_agent)
        const avail = ideTarget.agents.find((a) => a.available)
        const pick = (def && def.available ? def : avail || def || ideTarget.agents[0]) || null
        ideTarget.agent = pick ? pick.agent : ''
        ideTarget.mode = ''
        ideTarget.permission_mode = ''
      }
      const info = ideTarget.agents.find((a) => a.agent === ideTarget.agent)
      if (info && info.model && !ideTarget.model) ideTarget.model = info.model
      // 保存的目标选项在当前 Agent 不存在（或换过 Agent/版本）时清空，避免把无效值提交给设备。
      if (info) {
        const modeVals = (info.modes || []).map((x) => x && x.value)
        const permVals = (info.permissions || []).map((x) => x && x.value)
        if (ideTarget.mode && !modeVals.includes(ideTarget.mode)) ideTarget.mode = ''
        if (ideTarget.permission_mode && !permVals.includes(ideTarget.permission_mode)) ideTarget.permission_mode = ''
      }
    } else {
      ideTarget.devid = ''
      ideTarget.agents = []
      ideTarget.default_agent = ''
      ideTarget.agent = ''
      ideTarget.model = ''
      ideTarget.mode = ''
      ideTarget.permission_mode = ''
    }
    if (dv) saveTargetPrefs()
  } catch (e) {
    if (seq === targetProbeSeq) ideTarget.error = e.message || String(e)
  } finally {
    if (seq === targetProbeSeq) ideTarget.loading = false
  }
}
function onTargetDeviceChange(v) {
  const dev = typeof v === 'string' ? v : ''
  ideTarget.devid = dev
  ideTarget.agents = []
  ideTarget.agent = ''
  ideTarget.model = ''
  ideTarget.mode = ''
  ideTarget.permission_mode = ''
  if (!dev) {
    ideTarget.default_agent = ''
    ideTarget.error = ''
    saveTargetPrefs()
  }
  loadIdeTargets(dev)
}
function onTargetAgentChange(v) {
  const info = ideTarget.agents.find((a) => a.agent === v)
  ideTarget.model = (info && info.model) || ''
  ideTarget.mode = ''
  ideTarget.permission_mode = ''
  saveTargetPrefs()
}
function targetPayload() {
  const t = {}
  if (ideTarget.devid) {
    t.devid = ideTarget.devid
    t.agent = ideTarget.agent
    if (ideTarget.model) t.model = ideTarget.model
    if (ideTarget.mode) t.mode = ideTarget.mode
    if (ideTarget.permission_mode) t.permission_mode = ideTarget.permission_mode
  }
  return t
}

// ---- 智能开发流水线 ----
const STAGE_LABELS = {
  generate: 'AI 生成方案', skeleton: '生成项目骨架', develop: 'AI 开发实现',
  verify: '静态验证', compile: '编译动态库', package: '打包插件包',
  publish: '发布到插件中心', deploy: '部署到设备', debug: 'AI 调试',
  compile_fix: 'AI 修复编译', iterate: '提示词提炼',
}
function stageLabel(s) { return STAGE_LABELS[s] || s || '—' }
function fmtBytes(n) {
  const v = Number(n) || 0
  if (v >= 1024 * 1024) return (v / 1024 / 1024).toFixed(1) + ' MB'
  if (v >= 1024) return (v / 1024).toFixed(1) + ' KB'
  return v + ' B'
}
function jobStatusText(s) {
  if (s === 'queued') return '排队中'
  if (s === 'running') return '执行中'
  if (s === 'succeeded') return '已完成'
  if (s === 'failed') return '失败'
  if (s === 'cancelled') return '已取消'
  if (s === 'timeout') return '超时'
  return s || '未知'
}
function jobStatusType(s) {
  if (s === 'succeeded') return 'success'
  if (s === 'failed') return 'danger'
  if (s === 'running') return 'warning'
  return 'info'
}
function stageStatusText(s) {
  if (s === 'running') return '执行中'
  if (s === 'succeeded') return '成功'
  if (s === 'failed' || s === 'cancelled' || s === 'timeout') return jobStatusText(s)
  return '待执行'
}
function stageStatusType(s) {
  if (s === 'succeeded') return 'success'
  if (s === 'failed') return 'danger'
  if (s === 'running') return 'warning'
  return 'info'
}
function stageDuration(row) {
  if (!row || !row.started_ms) return '—'
  const end = row.finished_ms || Date.now()
  return Math.max(0, Math.round((end - row.started_ms) / 100) / 10) + ' s'
}
function stageDetailLines(row) {
  const d = (row && row.detail) || {}
  const out = []
  if (d.skipped) out.push('跳过：' + (d.reason || '无需执行'))
  if (d.summary) out.push('摘要：' + d.summary)
  if (d.model) out.push('模型：' + d.model)
  if (d.plugin_id) out.push('插件：' + d.plugin_id + (d.version ? ' v' + d.version : ''))
  if (d.prompt_id) out.push('提示词：#' + d.prompt_id + (d.prompt_version ? ' v' + d.prompt_version : ''))
  if (d.files !== undefined) out.push('模板文件：' + d.files + (d.has_source ? '（含源码）' : ''))
  if (d.source_bytes !== undefined) out.push('源码：' + fmtBytes(d.source_bytes))
  if (d.ok !== undefined) out.push('结果：' + (d.ok ? '通过' : '失败'))
  if (Array.isArray(d.issues) && d.issues.length) {
    out.push('静态问题：' + d.issues.map((x) => (x.severity || '') + ':' + (x.message || '')).join('；').slice(0, 300))
  }
  if (Array.isArray(d.ai_issues) && d.ai_issues.length) {
    out.push('AI 审查：' + d.ai_issues.map((x) => (x.severity || '') + ':' + (x.message || '')).join('；').slice(0, 300))
  }
  if (d.session_status) out.push('编程会话：' + ({ resumed: '已续接原会话', fallback: '原会话失效，已新建会话',
    new: '已新建会话', unavailable: '设备未返回会话标识', unsupported: '该 Agent 不支持续接' })[d.session_status])
  if (d.ai_verify_error) out.push('AI 审查失败：' + d.ai_verify_error)
  if (d.arch) out.push('架构：' + d.arch)
  if (d.size !== undefined) out.push('大小：' + fmtBytes(d.size))
  if (d.sha256) out.push('SHA256：' + d.sha256)
  if (d.path) out.push('产物：' + d.path)
  if (d.file) out.push('包文件：' + d.file)
  if (d.elapsed_ms !== undefined) out.push('耗时：' + d.elapsed_ms + ' ms')
  if (d.fixes !== undefined) out.push('修复次数：' + d.fixes)
  if (d.state) out.push('状态：' + d.state)
  if (d.batch_id) out.push('部署批次：' + d.batch_id)
  if (d.output) out.push('编译输出：' + String(d.output).trim().slice(0, 300))
  return out
}
const pipeline = reactive({
  intent: '', fix_version: '', arch: 'all', max_fix: 2, verify_ai: false, publish: false, deploy: false,
  publisher: '', changelog: '', deploy_devids: [],
  starting: false, running: false, polling: false, cancelling: false, error: '', job: null, syncedJobId: 0,
  tasksOpen: false, tasksLoading: false, tasksError: '', tasks: [], tasksTotal: 0, tasksPage: 1, tasksPageSize: 10,
  taskStatus: '', taskDevid: '',
})
const feedbackDraft = ref(null)
const feedbackError = ref('')
const feedbackAnalysis = ref(null)
const feedbackAnalysisLoading = ref(false)
const feedbackAnalysisError = ref('')
const feedbackConfirmation = ref(null)
const feedbackStartForm = ref(null)
const feedbackPublishForm = ref(null)
const feedbackPublish = reactive({ open: false, busy: false, verification: '', changelog: '' })
const releasedJob = ref(0)
const feedbackStartRules = {
  intent: [{ required: true, whitespace: true, message: '请确认本次修改需求', trigger: 'blur' }],
  fix_version: [{ required: true, pattern: /^[0-9]+[.][0-9]+[.][0-9]+([-+][0-9A-Za-z.+-]+)?$/,
    message: '请输入有效版本号，例如 1.2.1', trigger: 'blur' }],
}
const feedbackPublishRules = {
  verification: [{ required: true, whitespace: true, message: '请记录已执行的回归及结果', trigger: 'blur' }],
  changelog: [{ required: true, whitespace: true, message: '请填写更新说明', trigger: 'blur' }],
}
const jobFeedback = computed(() => pipeline.job?.target?.feedback)
const feedbackChanges = computed(() => jobFeedback.value ?
  pipelineStages.value.find(s => s.name === 'develop')?.detail?.changes?.slice(0, 20) || [] : [])
const feedbackTargetText = computed(() => {
  const target = feedbackDraft.value?.target
  if (!target) return '没有可用的已绑定会话，将基于已保存源码开始新会话'
  if (ideTarget.devid !== target.devid || ideTarget.agent !== target.agent) return '当前选择不是原 Agent；会使用当前目标已有会话或新建会话'
  return '优先尝试续接 ' + target.agent + ' 的原会话；会话失效时基于保存的源码重新开始'
})
async function analyzeFeedbackImage() {
  const f = feedbackDraft.value
  const att = f?.review?.attachments?.[0]
  if (!f || !att) return
  feedbackAnalysisLoading.value = true
  feedbackAnalysisError.value = ''
  try {
    const base = '/api/v1/plugins/' + encodeURIComponent(form.kind) + '/' + encodeURIComponent(form.plugin.id)
    const r = await Api.post(base + '/reviews/' + f.review.id + '/feedback-analyze', {
      review_id: f.review.id,
      attachment_id: att.id,
    })
    if (f !== feedbackDraft.value) return
    if (!r?.ok || !r.analysis_id) throw new Error(r?.error || '截图分析失败')
    feedbackAnalysis.value = {
      analysis_id: r.analysis_id,
      data: r.data || {},
      confirmed: false,
      confirming: false,
    }
  } catch (e) {
    feedbackAnalysisError.value = e.message || String(e)
  } finally {
    feedbackAnalysisLoading.value = false
  }
}
async function loadFeedbackAnalysisHistory() {
  const f = feedbackDraft.value
  const att = f?.review?.attachments?.[0]
  if (!f || !att) return
  try {
    const base = '/api/v1/plugins/' + encodeURIComponent(form.kind) + '/' + encodeURIComponent(form.plugin.id)
    const r = await Api.get(base + '/reviews/' + f.review.id + '/feedback-history')
    if (f !== feedbackDraft.value) return
    const analyses = Array.isArray(r?.data?.analyses) ? r.data.analyses : []
    const item = [...analyses].reverse().find(x => {
      if (x.status !== 'succeeded') return false
      const input = x.input
      const current = f.review.attachments
      if (input?.text !== f.review.content) return false
      if (!Array.isArray(input.attachments)) {
        return current.length === 1 && Number(input.attachment_id) === Number(att.id) && input.sha256 === att.sha256
      }
      return Number(input.review_updated_ms) === Number(f.review.updated_ms) &&
        input.attachments.length === current.length && input.attachments.every((item, i) =>
          Number(item.id) === Number(current[i].id) && item.sha256 === current[i].sha256)
    })
    if (item) feedbackAnalysis.value = { analysis_id: item.id, data: item.result || {}, confirmed: false, confirming: false }
  } catch (e) {
    feedbackAnalysisError.value = e.message || String(e)
  }
}
async function confirmFeedbackAnalysis() {
  const f = feedbackDraft.value
  const analysis = feedbackAnalysis.value
  if (!f || !analysis || !analysis.confirmed) return
  const att = f.review.attachments?.[0]
  if (!att) return
  analysis.confirming = true
  feedbackAnalysisError.value = ''
  try {
    const r = await Api.post('/api/v1/plugins/' + encodeURIComponent(form.kind) + '/' + encodeURIComponent(form.plugin.id) + '/reviews/' + f.review.id + '/feedback-confirm', {
      review_id: f.review.id, attachment_id: att.id, analysis_id: analysis.analysis_id || analysis.id, project_id: f.project,
      intent: String(pipeline.intent || '').trim(),
    })
    if (!r?.ok) throw new Error(r?.error || '确认反馈分析失败')
    feedbackConfirmation.value = r.data
    ElMessage.success('已确认截图分析，可以启动迭代')
  } catch (e) {
    feedbackAnalysisError.value = e.message || String(e)
  } finally {
    analysis.confirming = false
  }
}
function clearFeedbackDraft() {
  feedbackDraft.value = null
  feedbackAnalysis.value = null
  feedbackConfirmation.value = null
  pipeline.intent = ''
  pipeline.fix_version = ''
  router.replace({ path: '/plugins', query: { view: 'develop', sub: 'ide' } })
}
function goToFeedback() {
  const f = jobFeedback.value
  if (f) router.push({ path: '/plugins/' + encodeURIComponent(f.kind) + '/' + encodeURIComponent(f.plugin_id), query: { tab: 'reviews' } })
}
function downloadFeedbackPackage() {
  window.open('/api/v1/plugin-ide/pipeline/' + pipeline.job.id + '/artifact', '_blank', 'noopener')
}
async function submitFeedbackRelease() {
  if (!await feedbackPublishForm.value?.validate().catch(() => false)) return
  const jid = pipeline.job.id
  feedbackPublish.busy = true
  try {
    const result = await Api.post('/api/v1/plugin-ide/pipeline/' + jid + '/feedback-publish', {
      verification: feedbackPublish.verification, changelog: feedbackPublish.changelog,
    })
    if (!result?.ok) throw new Error(result?.error || '提交失败')
    releasedJob.value = jid
    feedbackPublish.open = false
    ElMessage.success(result.state === 'published' ? '修复已发布，原评论已回链' : '修复已提交审核，通过后将回链原评论')
    await pollPipeline(false)
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    feedbackPublish.busy = false
  }
}
const pipelineProgress = computed(() => pipeline.job?.progress || {})
const pipelineStages = computed(() => (pipeline.job?.stages || []).map(s => typeof s === 'string' ? { name: s } : s))
const pipelineDone = computed(() => pipelineStages.value.filter(s => s.status === 'succeeded').length)
const pipelineTotal = computed(() => pipelineProgress.value.stage_count || pipelineStages.value.length)
const pipelineStageCount = computed(() => pipelineDone.value + ' / ' + pipelineTotal.value)
const pipelinePercent = computed(() => pipelineTotal.value ? Math.round(100 * pipelineDone.value / pipelineTotal.value) : 0)
const pipelinePhaseText = computed(() => ({ starting: '准备中', running: '编程中', cancelling: '正在取消',
  waiting_capacity: '等待设备空闲', session_fallback: '原会话失效，准备新会话', done: '已结束' })[pipelineProgress.value.phase] || '等待设备响应')
const pipelineBusyForProject = computed(() => pipeline.running && pipeline.job?.project_id === projectId.value)
const pipelineJobKey = computed(() => 'plugin-ide:last-pipeline-job:' + auth.me?.id)
const pipelineResult = computed(() => {
  const stages = (pipeline.job && pipeline.job.stages) || []
  const by = (name) => (stages.find((s) => s.name === name) || {}).detail || {}
  const out = []
  const c = by('compile')
  if (c.arch) {
    out.push({
      label: '编译产物',
      value: (c.path || '-') + ' · ' + c.arch + ' · ' + fmtBytes(c.size) +
        ' · sha256 ' + (c.sha256 || '-') + (c.fixes ? ' · 修复 ' + c.fixes + ' 次' : ''),
    })
  }
  const pk = by('package')
  if (pk.file || pk.path) {
    out.push({
      label: '插件包',
      value: (pk.file || pk.path) + ' · ' + fmtBytes(pk.size) + ' · sha256 ' + (pk.sha256 || '-'),
    })
  }
  const pub = by('publish')
  if (pub.state) {
    out.push({
      label: '发布结果',
      value: 'state=' + pub.state + ' · ' + (pub.version || '') + ' · ' + (pub.arch || ''),
    })
  }
  const dep = by('deploy')
  if (dep.batch_id || dep.version) {
    out.push({
      label: '部署结果',
      value: 'batch=' + (dep.batch_id || '-') + ' · ' + (dep.version || '') + ' · ' + (dep.arch || ''),
    })
  }
  return out
})
function onPipelineDeployChange(v) {
  if (v) pipeline.publish = true
}
async function syncPipelineProject(job) {
  if (!projectId.value || projectId.value !== job.project_id) return
  try {
    const r = await Api.get('/api/v1/plugin-ide/projects/' + job.project_id)
    if (projectId.value !== job.project_id || pipeline.job?.id !== job.id || !r || r.ok !== true || !r.data) return
    const d = r.data
    suppressTracking = true
    applySpec(d.spec || {})
    setPreview({ spec: d.spec || {}, analysis: d.analysis || {}, files: d.files || [] })
    await nextTick()
    suppressTracking = false
    resetTrackingBaseline()
  } catch (e) {
    suppressTracking = false
  }
}
let pipelineListRequest = 0
let pipelineSelectionRequest = 0
async function loadPipelineTasks(background = false) {
  if (background && pipeline.tasksLoading) return
  const request = ++pipelineListRequest
  if (!background) pipeline.tasksLoading = true
  pipeline.tasksError = ''
  try {
    const qs = new URLSearchParams({ page: String(pipeline.tasksPage), page_size: String(pipeline.tasksPageSize) })
    if (pipeline.taskStatus) qs.set('status', pipeline.taskStatus)
    if (pipeline.taskDevid) qs.set('devid', pipeline.taskDevid)
    const r = await Api.get('/api/v1/plugin-ide/pipeline?' + qs.toString())
    if (!r || r.ok !== true) throw new Error((r && r.error) || '加载开发任务失败')
    if (request !== pipelineListRequest) return
    const d = r.data || {}
    pipeline.tasks = d.items || []
    pipeline.tasksTotal = d.total || 0
  } catch (e) {
    if (request === pipelineListRequest && !background) pipeline.tasksError = e.message || String(e)
  } finally {
    if (request === pipelineListRequest) pipeline.tasksLoading = false
  }
}
function resetPipelineTaskPage() {
  pipeline.tasksPage = 1
  return loadPipelineTasks()
}
function openPipelineTasks() {
  pipeline.tasksOpen = true
  resetPipelineTaskPage()
}
const pipelineTaskPoll = useVisiblePoll(() => loadPipelineTasks(true), 2500, { autoStart: false, immediate: false })
watch(() => pipeline.tasksOpen, open => open ? pipelineTaskPoll.start() : pipelineTaskPoll.stop())
async function selectPipelineTask(row, silent = false) {
  const request = ++pipelineSelectionRequest
  try {
    const r = await Api.get('/api/v1/plugin-ide/pipeline/' + row.id)
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取开发任务失败')
    if (request !== pipelineSelectionRequest) return false
    pipeline.job = r.data || row
    pipeline.error = ''
    localStorage.setItem(pipelineJobKey.value, String(pipeline.job.id))
    pipeline.running = ['queued', 'running'].includes(pipeline.job.status)
    pipeline.tasksOpen = false
    if (pipeline.running) pipelinePoll.start()
    else pipelinePoll.stop()
    return true
  } catch (e) {
    if (!silent && request === pipelineSelectionRequest) {
      pipeline.error = e.message || String(e)
      ElMessage.error(pipeline.error)
    }
    return false
  }
}
async function cancelPipeline() {
  const jobId = pipeline.job?.id
  if (!jobId || pipeline.cancelling || pipeline.job.cancel_requested) return
  try {
    await ElMessageBox.confirm('确定请求取消此任务？已生效的发布或部署不会撤销。', '取消开发任务', { type: 'warning' })
  } catch (e) { return }
  pipeline.cancelling = true
  try {
    const r = await Api.post('/api/v1/plugin-ide/pipeline/' + jobId + '/cancel', {})
    if (!r || r.ok !== true) throw new Error((r && r.error) || '取消开发任务失败')
    if (pipeline.job?.id === jobId) {
      pipeline.job.cancel_requested = true
      await pollPipeline(true)
    }
  } catch (e) {
    pipeline.error = e.message || String(e)
    ElMessage.error(pipeline.error)
  } finally {
    pipeline.cancelling = false
  }
}

async function pollPipeline(manual) {
  const jobId = pipeline.job?.id
  if (!jobId || pipeline.polling) return
  pipeline.polling = true
  try {
    const r = await Api.get('/api/v1/plugin-ide/pipeline/' + jobId)
    if (pipeline.job?.id !== jobId) return
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取流水线作业失败')
    pipeline.error = ''
    pipeline.job = r.data || pipeline.job
    const st = pipeline.job.status
    pipeline.running = st === 'queued' || st === 'running'
    if (!pipeline.running) {
      pipelinePoll.stop()
      if (st === 'succeeded' && pipeline.syncedJobId !== pipeline.job.id) {
        pipeline.syncedJobId = pipeline.job.id
        await syncPipelineProject(pipeline.job)
      }
      if (!pipeline.running) await loadConversation()
    }
  } catch (e) {
    if (pipeline.job?.id !== jobId) return
    const msg = e.message || String(e)
    pipeline.error = msg
    if (manual) ElMessage.error(msg)
  } finally {
    pipeline.polling = false
  }
}
const pipelinePoll = useVisiblePoll(() => pollPipeline(false), 2000, { autoStart: false, immediate: false })
async function createProvisionalProject(intent) {
  const text = Array.from(String(intent || '').trim().replace(/\s+/g, ' '))
  const spec = {
    kind: form.kind || 'agent',
    plugin: {
      id: 'ide-draft-' + Date.now().toString(36),
      name: text.slice(0, 24).join('') || '待生成插件',
      version: '0.1.0',
      arch: form.plugin.arch || 'all',
      description: '由插件 IDE 智能开发流水线自动生成',
      publisher: '',
      type: form.plugin.type || 'tool',
      category: form.plugin.category || 'other',
      tags: [],
      keywords: [],
      license: form.plugin.license || 'BSD-3-Clause',
      host_min: form.plugin.host_min || '1.6.220',
      default_enabled: false,
      changelog: '首个版本：由插件 IDE 智能开发流水线生成',
    },
    requirements: {
      background: text.slice(0, 1000).join(''), goal: '', users: '', inputs: '', outputs: '',
      non_goals: '', constraints: '', acceptance: '', scenarios: [],
    },
    capabilities: { root_call: false, background: false, persist_data: false, stream: false },
    ops: [baseOp()],
    ui: { order: 100, category: '工具', title: '', nav_id: 'main', nav_label: '功能', cards: [baseCard()] },
    verification: { notes: '', scenarios: [] },
  }
  const name = String(projectName.value || '').trim() || spec.plugin.name
  const r = await Api.post('/api/v1/plugin-ide/projects', { project_name: name, spec, step: step.value })
  if (!r || r.ok !== true) throw new Error((r && r.error) || '创建待开发项目失败')
  projectId.value = r.data.id
  projectName.value = r.data.project_name || name
  await loadConversation()
  historyCount.value += 1
  resetTrackingBaseline()
}
function messageImageUrl(msg, att) {
  return '/api/v1/plugin-ide/projects/' + msg.project_id + '/messages/' + msg.id + '/attachments/' + att.id
}
function removeConversationImage(index) {
  const [image] = conversation.images.splice(index, 1)
  if (image) URL.revokeObjectURL(image.url)
}
function clearConversationImages() {
  ++conversationDraft
  for (const image of conversation.images) URL.revokeObjectURL(image.url)
  conversation.images = []
}
function resetConversation() {
  ++conversationLoad
  clearConversationImages()
  Object.assign(conversation, { items: [], input: '', error: '', historyError: '', loading: false, total: 0, page: 1, pending: null })
}
function queueConversationFiles(files) {
  const draft = conversationDraft
  conversationQueue = conversationQueue.then(async () => {
    for (const file of files) {
      if (draft !== conversationDraft) return
      if (!file || !/^image\/(png|jpeg|webp)$/.test(file.type) || !file.size || file.size > 8 * 1024 * 1024) {
        ElMessage.warning('仅支持不超过 8 MiB 的 PNG、JPEG 或 WebP 截图')
        continue
      }
      const buf = new Uint8Array(await file.arrayBuffer())
      if (draft !== conversationDraft) return
      let binary = ''
      for (let i = 0; i < buf.length; i += 0x8000) binary += String.fromCharCode(...buf.subarray(i, i + 0x8000))
      const base64 = btoa(binary)
      if (conversation.images.some(x => x.image_base64 === base64)) continue
      if (conversation.images.length >= 6 || conversation.images.reduce((n, x) => n + x.size, 0) + file.size > 16 * 1024 * 1024) {
        ElMessage.warning('每条消息最多 6 张截图，合计不超过 16 MiB')
        continue
      }
      conversation.images.push({ key: base64, size: file.size, url: URL.createObjectURL(file), image_mime: file.type, image_base64: base64, annotations: [] })
    }
  }).catch(() => ElMessage.error('读取截图失败'))
}
function selectConversationImages(uploadFile) { queueConversationFiles([uploadFile?.raw]) }
function pasteConversationImage(event) {
  const files = [...(event.clipboardData?.items || [])].filter(x => x.type.startsWith('image/')).map(x => x.getAsFile()).filter(Boolean)
  if (files.length) { event.preventDefault(); queueConversationFiles(files) }
}
function onConversationKeydown(event) { if ((event.ctrlKey || event.metaKey) && event.key === 'Enter') { event.preventDefault(); sendConversation() } }
async function loadConversationPage(page) {
  conversation.page = page
  await loadConversation()
}
async function loadConversation() {
  const id = projectId.value, serial = ++conversationLoad
  if (!id) { conversation.items = []; conversation.total = 0; return }
  conversation.loading = true; conversation.historyError = ''
  try {
    const r = await Api.get('/api/v1/plugin-ide/projects/' + id + '/messages?order=desc&page=' + conversation.page + '&page_size=' + conversationPageSize)
    if (serial !== conversationLoad || id !== projectId.value) return
    if (!r?.ok) throw new Error(r?.error || '加载会话历史失败')
    conversation.items = [...(r.data?.items || [])].reverse()
    conversation.total = r.data?.total || 0
  } catch (e) {
    if (serial === conversationLoad) conversation.historyError = e.message || String(e)
  } finally {
    if (serial === conversationLoad) conversation.loading = false
  }
}
async function sendConversation(retry = false) {
  if (!canWrite.value || replay.active || conversation.sending || pipeline.running) return
  if (!retry && !conversation.input.trim() && !conversation.images.length) return
  if (retry && !conversation.pending) return
  conversation.sending = true
  conversation.error = ''
  try {
    if (!ideTarget.devid || !ideTarget.agent) throw new Error('请先配置设备编程 Agent')
    if (!retry) {
      await conversationQueue
      const text = conversation.input.trim()
      const images = conversation.images.map(x => ({ image_mime: x.image_mime, image_base64: x.image_base64, annotations: x.annotations }))
      const intent = text || '根据会话中的截图和上下文继续开发'
      if (!projectId.value) await createProvisionalProject(intent)
      const id = projectId.value
      const saved = await Api.post('/api/v1/plugin-ide/projects/' + id + '/messages', { role: 'user', text, images })
      if (!saved?.ok || !saved.data?.id) throw new Error(saved?.error || '保存会话消息失败')
      if (id !== projectId.value) return
      conversation.pending = { id: saved.data.id, intent }
      conversation.input = ''
      clearConversationImages()
      await loadConversationPage(1)
    }
    if (!conversation.pending) return
    const id = projectId.value
    const body = { devid: ideTarget.devid, agent: ideTarget.agent, model: ideTarget.model || '', mode: ideTarget.mode || '', permission_mode: ideTarget.permission_mode || '', intent: conversation.pending.intent, revise: !!String(form.sourceCode || '').trim(), max_fix: pipeline.max_fix, verify_ai: pipeline.verify_ai, conversation_message_id: conversation.pending.id }
    const r = await Api.post('/api/v1/plugin-ide/projects/' + id + '/pipeline', body)
    if (!r?.ok) throw new Error(r?.error || '启动会话开发失败')
    if (id !== projectId.value) return
    conversation.pending = null
    pipeline.job = { id: r.data.job_id, project_id: id, status: 'queued', target: body, stages: [], created_ms: Date.now(), finished_ms: 0 }
    pipeline.running = true; localStorage.setItem(pipelineJobKey.value, String(r.data.job_id)); pipelinePoll.start(); await pollPipeline(true)
  } catch (e) { conversation.error = e.message || String(e); ElMessage.error(conversation.error) } finally { conversation.sending = false }
}
function openSpecDrawer() { conversation.specOpen = true }

async function startPipeline(revise = false) {
  if (replay.active) return
  if (!canWrite.value) {
    ElMessage.warning('需要 plugin.publish 或 plugin.write 权限')
    return
  }
  if (feedbackDraft.value && (!revise || !await feedbackStartForm.value?.validate().catch(() => false))) return
  if (revise && feedbackDraft.value?.review?.attachments?.length && !feedbackConfirmation.value) {
    ElMessage.warning('请先分析截图并确认分析结果，再启动反馈迭代')
    return
  }
  if (revise && !String(pipeline.intent || '').trim()) {
    ElMessage.warning('请填写本次续开发的需求')
    return
  }
  if (!ideTarget.devid) {
    ElMessage.warning('请先在顶部「配置编程 Agent」选择目标设备')
    return
  }
  if (!ideTarget.agent) {
    ElMessage.warning('请先在顶部「配置编程 Agent」选择设备上的编程 Agent 类型')
    return
  }
  pipeline.starting = true
  pipeline.error = ''
  try {
    const intent = String(pipeline.intent || '').trim()
    const metaOk = revise || !metaRef.value || await validateMeta(false)
    let ready = false
    if (revise) {
      ready = !!projectId.value
    } else if (metaOk) {
      ready = await saveProject({ quiet: true, skipValidate: true })
      if (!ready) {
        pipeline.error = errorMsg.value || '保存草稿失败'
        ElMessage.error(pipeline.error)
        return
      }
    } else if (projectId.value) {
      // 已有项目：表单未填完时不必保存，流水线按需求重新生成或沿用项目已有方案
      if (metaRef.value) metaRef.value.clearValidate()
      ready = true
    } else if (intent) {
      // 只有需求即可启动：先建一个占位草稿项目，generate 阶段由设备编程 Agent 生成完整方案并覆盖
      if (metaRef.value) metaRef.value.clearValidate()
      await createProvisionalProject(intent)
      ready = true
    } else {
      if (metaRef.value) metaRef.value.clearValidate()
      await validateMeta(true)
      ElMessage.warning('请填写开发需求，或先补全必填的插件信息')
      return
    }
    if (!ready) return
    const body = {
      devid: ideTarget.devid, agent: ideTarget.agent, model: ideTarget.model || '',
      mode: ideTarget.mode || '', permission_mode: ideTarget.permission_mode || '', intent,
      arch: pipeline.arch, max_fix: pipeline.max_fix, verify_ai: pipeline.verify_ai,
      publish: !revise && (pipeline.publish || pipeline.deploy), deploy: !revise && pipeline.deploy,
    }
    if (revise) body.revise = true
    const f = feedbackDraft.value
    if (f) body.feedback = { review_id: f.review.id, updated_ms: f.review.updated_ms, fix_version: pipeline.fix_version.trim(),
      base_version: f.base, project_updated_ms: f.updated,
      ...(feedbackConfirmation.value ? { confirmation_id: feedbackConfirmation.value.confirmation_id || feedbackConfirmation.value.id } : {}) }

    if (body.publish) {
      if (pipeline.publisher.trim()) body.publisher = pipeline.publisher.trim()
      if (pipeline.changelog.trim()) body.changelog = pipeline.changelog.trim()
    }
    if (body.deploy) {
      body.deploy_devids = pipeline.deploy_devids.length ? [...pipeline.deploy_devids] : [ideTarget.devid]
    }
    const r = await Api.post('/api/v1/plugin-ide/projects/' + projectId.value + '/pipeline', body)
    if (!r || r.ok !== true) throw new Error((r && r.error) || '启动流水线失败')
    const d = r.data || {}
    if (f) clearFeedbackDraft()
    pipeline.job = {
      id: d.job_id, project_id: projectId.value, status: 'queued', stage: '',
      target: { devid: body.devid, agent: body.agent, model: body.model, mode: body.mode, permission_mode: body.permission_mode },
      stages: [], error: '', created_ms: Date.now(), finished_ms: 0,
    }
    pipeline.syncedJobId = 0
    pipeline.running = true
    ++pipelineSelectionRequest
    localStorage.setItem(pipelineJobKey.value, String(d.job_id))
    pipelinePoll.start()
    await pollPipeline(true)
    ElMessage.success('智能开发流水线已启动（作业 #' + d.job_id + '）')
  } catch (e) {
    pipeline.error = e.message || String(e)
    ElMessage.error(pipeline.error)
  } finally {
    pipeline.starting = false
  }
}

// ---- 提示词库 ----
const DEFAULT_PROMPT_STAGES = [
  { key: 'generate', label: '生成方案', description: '自然语言生成完整插件 spec' },
  { key: 'develop', label: '开发实现', description: '根据骨架实现完整插件源码' },
  { key: 'debug', label: '调试修复', description: '根据验证/运行错误修复源码' },
  { key: 'compile_fix', label: '修复编译', description: '根据编译错误修复源码' },
  { key: 'verify', label: '质量审查', description: '审查 spec 与源码质量' },
  { key: 'iterate', label: '提示词提炼', description: '根据运行统计提炼新提示词' },
]
const prompts = reactive({
  open: false, tab: 'list', stages: [], loading: false, error: '',
  items: [], total: 0, page: 1, pageSize: 10, stage: '', status: '',
  runs: { loading: false, error: '', items: [], total: 0, page: 1, pageSize: 10, stage: '' },
  editor: { open: false, id: 0, stage: 'generate', name: '', description: '', content: '', status: 'draft', saving: false, error: '' },
  iterate: { open: false, stage: 'generate', guidance: '', count: 5, activate: false, busy: false, error: '' },
})
const promptStageOptions = computed(() => {
  if (prompts.stages && prompts.stages.length) {
    return prompts.stages.map((s) => ({
      key: s.key, label: stageLabel(s.key), description: s.description || '',
    }))
  }
  return DEFAULT_PROMPT_STAGES
})
function promptStatusText(s) {
  if (s === 'active') return '生效'
  if (s === 'draft') return '草稿'
  if (s === 'archived') return '归档'
  return s || '—'
}
function promptStatusType(s) {
  if (s === 'active') return 'success'
  if (s === 'draft') return 'warning'
  return 'info'
}
function fmtShortTime(ms) {
  const t = Number(ms) || 0
  if (!t) return '—'
  const d = new Date(t)
  const p = (n) => String(n).padStart(2, '0')
  return `${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`
}
async function loadPrompts() {
  prompts.loading = true
  prompts.error = ''
  try {
    const qs = new URLSearchParams()
    qs.set('page', String(prompts.page))
    qs.set('page_size', String(prompts.pageSize))
    if (prompts.stage) qs.set('stage', prompts.stage)
    if (prompts.status) qs.set('status', prompts.status)
    const r = await Api.get('/api/v1/plugin-ide/prompts?' + qs.toString())
    if (!r || r.ok !== true) throw new Error((r && r.error) || '加载提示词失败')
    const d = r.data || {}
    prompts.items = d.items || []
    prompts.total = d.total || 0
    if (Array.isArray(d.stages) && d.stages.length) prompts.stages = d.stages
  } catch (e) {
    prompts.error = e.message || String(e)
  } finally {
    prompts.loading = false
  }
}
function searchPrompts() {
  prompts.page = 1
  loadPrompts()
}
function onPromptPage(p) {
  prompts.page = p
  loadPrompts()
}
async function loadPromptRuns() {
  const rn = prompts.runs
  rn.loading = true
  rn.error = ''
  try {
    const qs = new URLSearchParams()
    qs.set('page', String(rn.page))
    qs.set('page_size', String(rn.pageSize))
    if (rn.stage) qs.set('stage', rn.stage)
    const r = await Api.get('/api/v1/plugin-ide/prompts/runs?' + qs.toString())
    if (!r || r.ok !== true) throw new Error((r && r.error) || '加载运行记录失败')
    const d = r.data || {}
    rn.items = d.items || []
    rn.total = d.total || 0
  } catch (e) {
    rn.error = e.message || String(e)
  } finally {
    rn.loading = false
  }
}
function searchPromptRuns() {
  prompts.runs.page = 1
  loadPromptRuns()
}
function onPromptRunPage(p) {
  prompts.runs.page = p
  loadPromptRuns()
}
function openPrompts() {
  prompts.open = true
  prompts.tab = 'list'
  prompts.page = 1
  loadPrompts()
}
function onPromptTabChange(name) {
  if (name === 'runs') {
    prompts.runs.page = 1
    loadPromptRuns()
  } else {
    loadPrompts()
  }
}
function openPromptEditor(item) {
  const p = item || {}
  prompts.editor.id = p.id || 0
  prompts.editor.stage = p.stage || prompts.stage || 'generate'
  prompts.editor.name = p.name || ''
  prompts.editor.description = p.description || ''
  prompts.editor.content = p.content || ''
  prompts.editor.status = p.status || 'draft'
  prompts.editor.error = ''
  prompts.editor.open = true
}
function newPrompt() {
  if (!canWrite.value) return
  openPromptEditor({ stage: prompts.stage || 'generate', status: 'draft' })
}
function editPrompt(row) {
  openPromptEditor(row)
}
async function savePrompt() {
  const ed = prompts.editor
  if (!String(ed.content || '').trim()) {
    ed.error = '提示词内容不能为空'
    return
  }
  ed.saving = true
  ed.error = ''
  try {
    let r
    if (ed.id) {
      r = await Api.patch('/api/v1/plugin-ide/prompts/' + ed.id, {
        name: ed.name, description: ed.description, status: ed.status, content: ed.content,
      })
    } else {
      r = await Api.post('/api/v1/plugin-ide/prompts', {
        stage: ed.stage, name: ed.name || ed.stage, description: ed.description,
        status: ed.status, content: ed.content,
      })
    }
    if (!r || r.ok !== true) throw new Error((r && r.error) || '保存提示词失败')
    ed.open = false
    ElMessage.success('提示词已保存')
    await loadPrompts()
  } catch (e) {
    ed.error = e.message || String(e)
  } finally {
    ed.saving = false
  }
}
async function activatePrompt(row) {
  try {
    const r = await Api.post('/api/v1/plugin-ide/prompts/' + row.id + '/activate', {})
    if (!r || r.ok !== true) throw new Error((r && r.error) || '激活失败')
    ElMessage.success('已激活提示词 #' + row.id + '（' + stageLabel(row.stage) + ' v' + row.version + '）')
    await loadPrompts()
  } catch (e) {
    ElMessage.error('激活失败：' + (e.message || e))
  }
}
async function deletePrompt(row) {
  try {
    await ElMessageBox.confirm('确定删除提示词「' + (row.name || row.stage) + ' v' + row.version + '」？',
      '删除提示词', { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    const r = await Api.del('/api/v1/plugin-ide/prompts/' + row.id)
    if (!r || r.ok !== true) throw new Error((r && r.error) || '删除失败')
    ElMessage.success('已删除提示词')
    await loadPrompts()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}
function openPromptIterate(row) {
  prompts.iterate.stage = row ? row.stage : (prompts.stage || 'generate')
  prompts.iterate.guidance = ''
  prompts.iterate.count = 5
  prompts.iterate.activate = false
  prompts.iterate.error = ''
  prompts.iterate.open = true
}
async function runPromptIterate() {
  const it = prompts.iterate
  if (it.busy) return
  it.busy = true
  it.error = ''
  try {
    const body = {
      stage: it.stage, guidance: it.guidance, count: it.count, activate: it.activate,
      project_id: projectId.value || 0,
    }
    if (ideTarget.devid) body.target = targetPayload()
    const r = await Api.post('/api/v1/plugin-ide/prompts/iterate', body)
    if (!r || r.ok !== true) throw new Error((r && r.error) || 'AI 提炼失败')
    const d = r.data || {}
    it.open = false
    ElMessage.success('已提炼提示词 v' + (d.new_version || '') +
      (d.activated ? ' 并激活' : '，保存为草稿') + (d.summary ? '：' + d.summary : ''))
    await loadPrompts()
    if (prompts.tab === 'runs') await loadPromptRuns()
    if (d.prompt && d.prompt.id) openPromptEditor(d.prompt)
  } catch (e) {
    it.error = e.message || String(e)
    ElMessage.error(it.error)
  } finally {
    it.busy = false
  }
}


// ---- 开发历史：记录、差异详情与逐步回放 ----
const REPLAY_SPEEDS = [0.5, 1, 2, 4]
const historyOrderOptions = [
  { label: '最新在前', value: 'desc' },
  { label: '最早在前', value: 'asc' },
]
const historyCount = ref(0)
const history = reactive({
  open: false, projectId: 0, projectName: '', loading: false, error: '',
  items: [], total: 0, page: 1, pageSize: 10, order: 'desc',
  snapshotCount: 0, lastMs: 0,
  selectedId: 0, detail: null, detailLoading: false, snapshotPanels: [],
})
const replay = reactive({
  loading: false, active: false, playing: false, index: 0, seq: 0,
  total: 0, speed: 1, event: null, list: [], timer: null,
})
const historyTitle = computed(() => '开发历史' + (history.projectName ? ' · ' + history.projectName : ''))
const historyLastText = computed(() => (history.lastMs ? fmtTime(history.lastMs) : '—'))
const HIST_DETAIL_LABELS = {
  intent: '需求描述', mode: '工作模式', model: '模型', summary: '摘要',
  notes: '假设与说明', warnings: '告警/提示', filename: '文件名',
  sha256: 'SHA256', size: '字节大小', warning_count: '告警数',
  files_count: '生成文件数', file: '骨架文件', ok: '结果',
  project_name: '项目名', kind: '宿主', plugin_id: '插件 ID',
  status: '状态', error: '错误', permission_mode: '编程权限',
}
const histDetailItems = computed(() => {
  const det = (history.detail && history.detail.detail) || {}
  const out = []
  for (const k of Object.keys(det)) {
    const v = det[k]
    if (v === undefined || v === null || (v === '' && k !== 'permission_mode' && k !== 'mode')) continue
    const label = HIST_DETAIL_LABELS[k] || k
    if (Array.isArray(v)) {
      out.push({ key: k, label, list: v.map((x) => (typeof x === 'object' && x !== null ? JSON.stringify(x) : String(x))) })
    } else if (typeof v === 'object') {
      out.push({ key: k, label, text: JSON.stringify(v) })
    } else {
      out.push({ key: k, label, text: v === '' ? '跟随 Agent 默认' : (typeof v === 'boolean' ? (v ? '是' : '否') : String(v)) })
    }
  }
  return out
})

let trackingBaseline = ''
let suppressTracking = false
let pendingEditTimer = null
let eventQueue = []
let flushChain = null

function currentSpecSnapshot() {
  try { return buildSpec() } catch (e) { return null }
}
function clearPendingEdit() {
  if (pendingEditTimer) { clearTimeout(pendingEditTimer); pendingEditTimer = null }
}
function resetTrackingBaseline() {
  clearPendingEdit()
  const sp = currentSpecSnapshot()
  trackingBaseline = sp ? JSON.stringify(sp) : ''
}
watch(form, () => {
  if (!projectId.value || !canWrite.value || suppressTracking || replay.active) return
  clearPendingEdit()
  pendingEditTimer = setTimeout(() => {
    pendingEditTimer = null
    if (!projectId.value || !canWrite.value || suppressTracking || replay.active) return
    const spec = currentSpecSnapshot()
    if (!spec) return
    const s = JSON.stringify(spec)
    if (s === trackingBaseline) return
    trackingBaseline = s
    eventQueue.push({ source: 'ui', kind: 'ui.edit', step: step.value, spec })
    flushEvents()
  }, 1200)
}, { deep: true })

async function flushEvents() {
  if (!eventQueue.length) return
  const pid = projectId.value
  if (!pid) { eventQueue = []; return }
  while (flushChain) {
    try { await flushChain } catch (e) { /* ignore */ }
  }
  const batch = eventQueue.splice(0, 20)
  if (!batch.length) return
  flushChain = (async () => {
    try {
      const r = await Api.post('/api/v1/plugin-ide/projects/' + pid + '/events', { items: batch })
      if (!r || r.ok !== true) throw new Error((r && r.error) || '记录开发历史失败')
      const d = r.data || {}
      const n = Array.isArray(d.events) ? d.events.length : 0
      if (n && pid === projectId.value) {
        historyCount.value += n
        if (history.projectId === pid && history.open) loadHistory(false)
      }
    } catch (e) {
      resetTrackingBaseline()
    }
  })()
  try { await flushChain } finally { flushChain = null }
  if (eventQueue.length) return flushEvents()
}

async function recordEvent(kind, title, detail, opts = {}) {
  if (!projectId.value || !canWrite.value) return
  const item = { source: opts.source || 'ui', kind, title, step: opts.step != null ? opts.step : step.value }
  if (detail && typeof detail === 'object') item.detail = detail
  if (opts.spec && typeof opts.spec === 'object') item.spec = opts.spec
  if (opts.spec || opts.resetBaseline) {
    clearPendingEdit()
    const sp = currentSpecSnapshot()
    trackingBaseline = sp ? JSON.stringify(sp) : ''
  }
  eventQueue.push(item)
  if (opts.immediate === false) return
  await flushEvents()
}

async function loadHistory(showLoading = true) {
  const pid = history.projectId
  if (!pid) return
  if (showLoading) history.loading = true
  history.error = ''
  try {
    const qs = new URLSearchParams()
    qs.set('page', String(history.page))
    qs.set('page_size', String(history.pageSize))
    if (history.order === 'asc') qs.set('order', 'asc')
    const r = await Api.get('/api/v1/plugin-ide/projects/' + pid + '/events?' + qs.toString())
    if (!r || r.ok !== true) throw new Error((r && r.error) || '查询开发历史失败')
    if (history.projectId !== pid) return
    const d = r.data || {}
    history.items = Array.isArray(d.items) ? d.items : []
    history.total = Number(d.total) || 0
    history.snapshotCount = Number(d.snapshot_count) || 0
    history.lastMs = Number(d.last_ms) || 0
  } catch (e) {
    history.error = e.message || String(e)
  } finally {
    if (showLoading) history.loading = false
  }
}
function onHistoryPage(p) {
  history.page = p
  loadHistory()
}
function onHistoryOrderChange() {
  history.page = 1
  loadHistory()
}
function historyRowClass({ row }) {
  const cls = []
  if (history.selectedId && row.id === history.selectedId) cls.push('hist-row-selected')
  if (replay.active && row.seq === replay.seq) cls.push('hist-row-current')
  return cls.join(' ')
}
function selectHistoryRow(row) {
  if (!row || !row.id) return
  history.selectedId = row.id
  loadHistoryDetail(row.id)
}
async function loadHistoryDetail(id) {
  history.detailLoading = true
  try {
    const r = await Api.get('/api/v1/plugin-ide/projects/' + history.projectId + '/events/' + id)
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取历史详情失败')
    history.detail = r.data || null
    history.snapshotPanels = []
  } catch (e) {
    history.detail = null
    ElMessage.error('读取历史详情失败：' + (e.message || e))
  } finally {
    history.detailLoading = false
  }
}
function diffTagType(op) {
  if (op === 'add') return 'success'
  if (op === 'remove') return 'danger'
  return 'warning'
}
function diffOpText(op) {
  if (op === 'add') return '新增'
  if (op === 'remove') return '删除'
  return '修改'
}
function diffText(v) {
  if (v === undefined) return '（无）'
  if (v === null) return 'null'
  if (typeof v === 'object') return JSON.stringify(v)
  const s = String(v)
  return s === '' ? '（空）' : s
}
function clearReplayTimer() {
  if (replay.timer) { clearTimeout(replay.timer); replay.timer = null }
}
function stopReplay() {
  replay.playing = false
  replay.active = false
  clearReplayTimer()
  replay.event = null
  replay.index = 0
  replay.seq = 0
  replay.total = 0
}
async function loadReplayTimeline() {
  replay.loading = true
  try {
    const pid = history.projectId || projectId.value
    const all = []
    let page = 1
    let total = 0
    do {
      const r = await Api.get('/api/v1/plugin-ide/projects/' + pid + '/events?order=asc&page=' + page + '&page_size=100')
      if (!r || r.ok !== true) throw new Error((r && r.error) || '读取历史时间线失败')
      const d = r.data || {}
      total = Number(d.total) || 0
      const items = Array.isArray(d.items) ? d.items : []
      all.push(...items)
      if (!items.length) break
      page += 1
    } while (all.length < total && page <= 50)
    replay.list = all
    return all
  } finally {
    replay.loading = false
  }
}
function syncHistoryPageToSeq(seq) {
  if (!history.open || !history.total) return
  const size = history.pageSize
  let page = 1
  if (history.order === 'asc') page = Math.floor((seq - 1) / size) + 1
  else page = Math.floor((history.total - seq) / size) + 1
  page = Math.max(1, Math.min(page, Math.ceil(history.total / size) || 1))
  if (page !== history.page) {
    history.page = page
    loadHistory(false)
  }
}
async function applyReplayIndex(idx) {
  if (!replay.list.length) return
  const clamped = Math.max(0, Math.min(idx, replay.list.length - 1))
  const item = replay.list[clamped]
  replay.index = clamped
  replay.seq = item.seq || 0
  const pid = history.projectId || projectId.value
  try {
    const r = await Api.get('/api/v1/plugin-ide/projects/' + pid + '/events/' + item.id)
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取历史步骤失败')
    const ev = r.data || item
    replay.event = ev
    replay.seq = ev.seq || item.seq || 0
    history.selectedId = ev.id || item.id
    history.detail = ev
    history.snapshotPanels = []
    suppressTracking = true
    if (ev.snapshot && typeof ev.snapshot === 'object') applySpec(ev.snapshot)
    const st = Number(ev.step)
    step.value = Number.isInteger(st) && st >= 0 && st <= 4 ? st : 0
    preview.value = null
    errorMsg.value = ''
    await nextTick()
    if (metaRef.value && metaRef.value.clearValidate) metaRef.value.clearValidate()
    suppressTracking = false
    resetTrackingBaseline()
    syncHistoryPageToSeq(replay.seq)
  } catch (e) {
    suppressTracking = false
    ElMessage.error('回放失败：' + (e.message || e))
    stopReplay()
  }
}
async function beginReplay(autoPlay = true, fromSeq = 0) {
  if (!projectId.value) { ElMessage.warning('请先保存草稿再回放'); return }
  if (replay.loading) return
  await flushEvents()
  if (!history.projectId) history.projectId = projectId.value
  stopReplay()
  try {
    const list = await loadReplayTimeline()
    if (!list.length) { ElMessage.info('暂无开发历史可回放'); return }
    history.total = list.length
    history.order = 'asc'
    history.page = 1
    if (history.open) loadHistory(false)
    let idx = 0
    if (fromSeq > 0) {
      const i = list.findIndex((e) => e.seq === fromSeq)
      if (i >= 0) idx = i
    }
    replay.active = true
    replay.total = list.length
    await applyReplayIndex(idx)
    replay.playing = !!autoPlay
    if (autoPlay) scheduleReplayNext()
  } catch (e) {
    stopReplay()
    ElMessage.error('回放失败：' + (e.message || e))
  }
}
function scheduleReplayNext() {
  clearReplayTimer()
  if (!replay.playing || !replay.active) return
  const delay = Math.round(1400 / (Number(replay.speed) || 1))
  replay.timer = setTimeout(async () => {
    replay.timer = null
    if (!replay.playing || !replay.active) return
    if (replay.index >= replay.list.length - 1) { replay.playing = false; return }
    await applyReplayIndex(replay.index + 1)
    if (replay.playing && replay.active) scheduleReplayNext()
  }, delay)
}
async function replayStep(delta) {
  if (!replay.active) return
  replay.playing = false
  clearReplayTimer()
  const idx = replay.index + delta
  if (idx < 0 || idx >= replay.list.length) return
  await applyReplayIndex(idx)
}
async function toggleReplayPlay() {
  if (!replay.active) { await beginReplay(true, 0); return }
  if (replay.playing) {
    replay.playing = false
    clearReplayTimer()
    return
  }
  if (replay.index >= replay.list.length - 1) await applyReplayIndex(0)
  replay.playing = true
  scheduleReplayNext()
}
function onReplaySpeedChange() {
  if (replay.playing && replay.active) scheduleReplayNext()
}
function onHistoryClosed() {
  // 关闭抽屉不打断回放：暂停自动播放，保留回放横幅与表单步骤
  if (replay.active) {
    replay.playing = false
    clearReplayTimer()
  }
}
async function openHistory() {
  if (!projectId.value) {
    ElMessage.warning('请先保存草稿，保存后会自动记录开发历史')
    return
  }
  await flushEvents()
  stopReplay()
  history.projectId = projectId.value
  history.projectName = String(projectName.value || '')
  history.page = 1
  history.selectedId = 0
  history.detail = null
  history.snapshotPanels = []
  history.order = 'desc'
  history.open = true
  await loadHistory()
}
async function openProjectHistory(row) {
  await openProject(row.id)
  if (projectId.value === row.id) await openHistory()
}
async function loadStepToForm() {
  const d = history.detail
  if (!d) return
  if (!d.snapshot || typeof d.snapshot !== 'object') {
    ElMessage.warning('该步骤没有可用方案快照')
    return
  }
  if (replay.active) stopReplay()
  suppressTracking = true
  applySpec(d.snapshot)
  const st = Number(d.step)
  step.value = Number.isInteger(st) && st >= 0 && st <= 4 ? st : 0
  preview.value = null
  errorMsg.value = ''
  await nextTick()
  if (metaRef.value && metaRef.value.clearValidate) metaRef.value.clearValidate()
  suppressTracking = false
  resetTrackingBaseline()
  ElMessage.success('已载入第 ' + d.seq + ' 步方案到表单，可继续编辑并保存')
}


const metaRules = {
  'plugin.id': [
    { required: true, message: '插件 ID 必填', trigger: 'blur' },
    { pattern: /^[a-z][a-z0-9_-]{1,39}$/, message: '小写字母开头，2-40 位，仅 a-z0-9_-', trigger: 'blur' },
  ],
  'plugin.name': [{ required: true, message: '显示名称必填', trigger: 'blur' }],
  'plugin.version': [
    { required: true, message: '版本必填', trigger: 'blur' },
    { pattern: /^\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?(\+[0-9A-Za-z.-]+)?$/, message: 'SemVer 格式，如 0.1.0', trigger: 'blur' },
  ],
  'plugin.type': [{ required: true, message: '请选择插件类型', trigger: 'change' }],
  'plugin.category': [{ required: true, message: '请选择功能分类', trigger: 'change' }],
  'plugin.license': [{ required: true, message: '许可证必填', trigger: 'blur' }],
  'plugin.description': [{ required: true, message: '插件描述必填', trigger: 'blur' }],
  'plugin.changelog': [{ required: true, message: '变更日志必填', trigger: 'blur' }],
}

async function validateMeta(jump = false) {
  if (!metaRef.value) return true
  try {
    await metaRef.value.validate()
    return true
  } catch (e) {
    if (jump) step.value = 0
    return false
  }
}

function onKindChange(kind) {
  const k = typeof kind === 'string' ? kind : form.kind
  form.kind = k
  const h = hosts.value.find((x) => x.kind === k)
  if (h && h.defaults) {
    const d = h.defaults
    form.plugin.arch = d.arch || 'all'
    form.plugin.host_min = d.host_min || '1.6.220'
    form.ui.order = d.order || form.ui.order
  }
  if (k !== 'agent') {
    form.capabilities.root_call = false
    form.capabilities.stream = false
  }
}
function onPluginTypeChange() {
  const cats = enabledCategories(form.plugin.type)
  if (!cats.some((c) => c.key === form.plugin.category)) {
    form.plugin.category = cats.length ? cats[0].key : ''
  }
}

function nextStep() {
  if (step.value === 0) {
    validateMeta(true).then((ok) => { if (ok) step.value = 1 })
    return
  }
  step.value = Math.min(STEPS.length - 1, step.value + 1)
}

function addOp() {
  if (form.ops.length >= (limits.value.ops_max || 20)) return
  const n = form.ops.length + 1
  form.ops.push({
    name: 'op_' + n, title: '操作 ' + n, description: '', write: false, timeout_ms: 9000,
    params: [], returns: [],
  })
}
function removeOp(i) {
  if (form.ops.length <= 1) return
  form.ops.splice(i, 1)
}
function addParam(op) {
  if (op.params.length >= 20) return
  op.params.push({ name: '', type: 'string', desc: '', required: false })
}
function addReturn(op) {
  if (op.returns.length >= 20) return
  op.returns.push({ key: '', type: 'string', desc: '' })
}

function newCardForType(type) {
  const first = form.ops.length ? form.ops[0].name : ''
  const c = baseCard()
  c.type = type
  c.load = first
  c.submit = first
  if (type === 'kv') {
    c.columns = 2
    c.items = [{ label: '名称', key: 'name', format: '' }]
  } else if (type === 'form') {
    c.fields = [{ key: 'value', label: '值', type: 'text', required: false, placeholder: '', hint: '', optionsText: '' }]
  } else if (type === 'table') {
    c.columns = [{ key: 'name', label: '名称', format: '', width: '', min_width: '', warn_at: '', danger_at: '' }]
    c.data_path = 'rows'
  } else if (type === 'text') {
    c.key = 'text'
    c.plain = true
    c.hide_when_empty = true
  } else if (type === 'actions') {
    c.items = [{ label: '执行', op: first, confirm: '' }]
  } else if (type === 'fs') {
    c.load = ''
    c.submit = ''
    c.path_from_sel = ''
  } else if (type === 'console') {
    c.submit = ''
    c.load = first
    c.fields = []
  }
  return c
}
function addCard() {
  if (form.ui.cards.length >= (limits.value.cards_max || 20)) return
  const c = newCardForType('kv')
  c.id = 'card-' + (form.ui.cards.length + 1)
  c.title = '卡片 ' + (form.ui.cards.length + 1)
  c.items = [{ label: '名称', key: 'name', format: '' }]
  form.ui.cards.push(c)
}
function removeCard(i) {
  if (form.ui.cards.length <= 1) return
  form.ui.cards.splice(i, 1)
}
function onCardTypeChange(card) {
  const t = card.type
  const first = opOptions.value.length ? opOptions.value[0].value : ''
  Object.assign(card, {
    columns: t === 'kv' ? 2 : (t === 'table'
      ? [{ key: 'name', label: '名称', format: '', width: '', min_width: '', warn_at: '', danger_at: '' }]
      : undefined),
    items: t === 'kv' ? [{ label: '名称', key: 'name', format: '' }]
      : (t === 'actions' ? [{ label: '执行', op: first, confirm: '' }] : []),
    fields: t === 'form'
      ? [{ key: 'value', label: '值', type: 'text', required: false, placeholder: '', hint: '', optionsText: '' }]
      : (t === 'console' ? [] : []),
    submit: t === 'form' ? first : '',
    submit_text: t === 'form' || t === 'console' ? '执行' : card.submit_text,
    show_result: t === 'form' ? true : card.show_result,
    result_title: t === 'form' || t === 'console' ? '执行结果' : card.result_title,
    confirm: t === 'form' ? '' : card.confirm,
    load: (t === 'kv' || t === 'table' || t === 'text' || t === 'console') ? first : '',
    data_path: t === 'table' ? 'rows' : card.data_path,
    key: t === 'text' ? 'text' : card.key,
    plain: t === 'text' ? true : card.plain,
    hide_when_empty: t === 'text' ? true : card.hide_when_empty,
    path_from_sel: t === 'fs' ? (card.path_from_sel || '') : '',
    select: '', select_key: '', auto_select: false, hide_empty_columns: false, empty: '',
    result_path: '', display: 'inline', trigger: '', region: '', no_refresh: false,
  })
}
function addKvItem(card) {
  if (card.items.length >= 30) return
  card.items.push({ label: '', key: '', format: '' })
}
function addFormField(card) {
  if (card.fields.length >= 30) return
  card.fields.push({ key: '', label: '', type: 'text', required: false, placeholder: '', hint: '', optionsText: '' })
}
function addTableColumn(card) {
  if (!Array.isArray(card.columns) || card.columns.length >= 20) return
  card.columns.push({ key: '', label: '', format: '', width: '', min_width: '', warn_at: '', danger_at: '' })
}
function addActionItem(card) {
  if (card.items.length >= 20) return
  card.items.push({ label: '', op: opOptions.value.length ? opOptions.value[0].value : '', confirm: '' })
}
function addScenario() {
  if (form.verification.scenarios.length >= 20) return
  form.verification.scenarios.push({ name: '', expected: '', steps: [] })
}

// ---- 规格构造与载入 ----
function buildSpec(includeSource = true) {
  const p = form.plugin
  const plugin = {
    id: String(p.id || '').trim(), name: String(p.name || '').trim(), version: String(p.version || '').trim(),
    arch: p.arch || 'all', description: String(p.description || '').trim(),
    publisher: String(p.publisher || '').trim(), type: p.type || 'tool', category: p.category || '',
    tags: Array.isArray(p.tags) ? p.tags : [], keywords: Array.isArray(p.keywords) ? p.keywords : [],
    license: String(p.license || '').trim(), host_min: String(p.host_min || '').trim(),
    default_enabled: !!p.default_enabled, changelog: String(p.changelog || '').trim(),
  }
  const req = form.requirements
  const requirements = {
    background: req.background || '', goal: req.goal || '', users: req.users || '',
    inputs: req.inputs || '', outputs: req.outputs || '', non_goals: req.non_goals || '',
    constraints: req.constraints || '', acceptance: req.acceptance || '',
    scenarios: Array.isArray(req.scenarios) ? req.scenarios : [],
  }
  const ops = form.ops.map((op) => ({
    name: String(op.name || '').trim(), title: String(op.title || '').trim(),
    description: op.description || '', write: !!op.write,
    timeout_ms: Number(op.timeout_ms) || 9000,
    params: (op.params || []).map((pp) => ({
      name: String(pp.name || '').trim(), type: pp.type || 'string', desc: pp.desc || '',
      required: !!pp.required,
    })),
    returns: (op.returns || []).map((r) => ({
      key: String(r.key || '').trim(), type: r.type || 'string', desc: r.desc || '',
    })),
  }))
  const posNum = (v, max) => {
    const n = Number(v)
    return Number.isFinite(n) && n > 0 ? Math.min(Math.round(n), max) : 0
  }
  const cards = form.ui.cards.map((c) => {
    const base = {
      id: String(c.id || '').trim(), type: c.type || 'kv', title: String(c.title || '').trim(),
      sub: String(c.sub || '').trim(), span: Number(c.span) || 2, refresh_ms: Number(c.refresh_ms) || 0,
    }
    if (c.region) base.region = c.region
    if (c.no_refresh) base.no_refresh = true
    if (c.type === 'kv') {
      base.load = c.load || ''
      base.columns = Number(c.columns) || 2
      base.items = (c.items || []).map((it) => {
        const x = { label: it.label || '', key: String(it.key || '').trim() }
        if (it.format) x.format = it.format
        return x
      })
    } else if (c.type === 'form') {
      base.submit = c.submit || ''
      base.submit_text = c.submit_text || '执行'
      base.show_result = c.show_result !== false
      base.result_title = c.result_title || '执行结果'
      if (c.display && c.display !== 'inline') base.display = c.display
      if (c.trigger) base.trigger = c.trigger
      if (c.confirm) base.confirm = c.confirm
      base.fields = (c.fields || []).map((f) => {
        const x = {
          key: String(f.key || '').trim(), label: f.label || '', type: f.type || 'text',
          required: !!f.required,
        }
        if (f.placeholder) x.placeholder = f.placeholder
        if (f.hint) x.hint = f.hint
        if (f.type === 'select' || f.type === 'radio') {
          const opts = String(f.optionsText || '').split(',').map((s) => s.trim()).filter(Boolean).map((s) => {
            const i = s.indexOf('=')
            return i > 0 ? { label: s.slice(0, i).trim(), value: s.slice(i + 1).trim() } : { label: s, value: s }
          }).filter((o) => o.value)
          if (opts.length) x.options = opts
        }
        return x
      })
    } else if (c.type === 'table') {
      base.load = c.load || ''
      base.data_path = c.data_path || 'rows'
      if (c.empty) base.empty = c.empty
      if (c.select) base.select = c.select
      if (c.select_key) base.select_key = String(c.select_key).trim()
      if (c.auto_select) base.auto_select = true
      if (c.hide_empty_columns) base.hide_empty_columns = true
      base.columns = (c.columns || []).map((col) => {
        const x = { key: String(col.key || '').trim(), label: col.label || '' }
        if (col.format) x.format = col.format
        const width = posNum(col.width, 600)
        const minw = posNum(col.min_width, 600)
        const warn = posNum(col.warn_at, 100)
        const danger = posNum(col.danger_at, 100)
        if (width) x.width = width
        if (minw) x.min_width = minw
        if (warn) x.warn_at = warn
        if (danger) x.danger_at = danger
        return x
      })
    } else if (c.type === 'text') {
      base.load = c.load || ''
      base.key = String(c.key || '').trim()
      base.plain = c.plain !== false
      base.hide_when_empty = c.hide_when_empty !== false
    } else if (c.type === 'actions') {
      base.items = (c.items || []).map((it) => {
        const x = { label: it.label || '', op: it.op || '' }
        if (it.confirm) x.confirm = it.confirm
        return x
      })
    } else if (c.type === 'fs') {
      const pfs = String(c.path_from_sel || '').trim()
      if (pfs) base.path_from_sel = pfs
    } else if (c.type === 'console') {
      if (c.load) base.load = c.load
      if (c.submit) base.submit = c.submit
      base.submit_text = c.submit_text || '执行'
      if (c.result_path) base.result_path = String(c.result_path).trim()
      if (c.result_title) base.result_title = c.result_title
      if (c.empty) base.empty = c.empty
      if (Array.isArray(c.fields) && c.fields.length) {
        base.fields = c.fields.map((f) => {
          const x = {
            key: String(f.key || '').trim(), label: f.label || '', type: f.type || 'text',
            required: !!f.required,
          }
          if (f.placeholder) x.placeholder = f.placeholder
          if (f.hint) x.hint = f.hint
          if (f.type === 'select' || f.type === 'radio') {
            const opts = String(f.optionsText || '').split(',').map((s) => s.trim()).filter(Boolean).map((s) => {
              const i = s.indexOf('=')
              return i > 0 ? { label: s.slice(0, i).trim(), value: s.slice(i + 1).trim() } : { label: s, value: s }
            }).filter((o) => o.value)
            if (opts.length) x.options = opts
          }
          return x
        })
      }
    }
    return base
  })
  const spec = {
    kind: form.kind,
    plugin,
    requirements,
    capabilities: { ...form.capabilities },
    ops,
    ui: {
      order: Number(form.ui.order) || 100, category: form.ui.category || '工具', title: form.ui.title || '',
      nav_id: String(form.ui.nav_id || '').trim() || 'main',
      nav_label: String(form.ui.nav_label || '').trim() || '功能',
      cards,
    },
    verification: {
      notes: form.verification.notes || '',
      scenarios: (form.verification.scenarios || []).map((sc) => ({
        name: sc.name || '', expected: sc.expected || '',
        steps: Array.isArray(sc.steps) ? sc.steps : [],
      })),
    },
  }
  if (includeSource && String(form.sourceCode || '').trim()) spec.source = form.sourceCode
  return spec
}

function opFromSpec(o) {
  return {
    name: o.name || '', title: o.title || '', description: o.description || '',
    write: !!o.write, timeout_ms: o.timeout_ms || 9000,
    params: (o.params || []).map((p) => ({
      name: p.name || '', type: p.type || 'string', desc: p.desc || '', required: !!p.required,
    })),
    returns: (o.returns || []).map((r) => ({ key: r.key || '', type: r.type || 'string', desc: r.desc || '' })),
  }
}
function fieldFromSpec(f) {
  return {
    key: f.key || '', label: f.label || '', type: f.type || 'text', required: !!f.required,
    placeholder: f.placeholder || '', hint: f.hint || '',
    optionsText: (f.options || []).map((o) => (o.label && o.label !== o.value ? o.label + '=' + o.value : o.value)).join(','),
  }
}
function cardFromSpec(c) {
  const base = baseCard()
  const type = c.type || 'kv'
  const out = Object.assign(base, {
    id: c.id || '', type, title: c.title || '', sub: c.sub || '',
    span: c.span || 2, refresh_ms: c.refresh_ms || 0,
    region: c.region || '', no_refresh: !!c.no_refresh,
  })
  if (type === 'kv') {
    out.load = c.load || ''
    out.columns = c.columns || 2
    out.items = (c.items || []).map((it) => ({ label: it.label || '', key: it.key || '', format: it.format || '' }))
  } else if (type === 'form') {
    out.submit = c.submit || ''
    out.submit_text = c.submit_text || '执行'
    out.show_result = c.show_result !== false
    out.result_title = c.result_title || '执行结果'
    out.display = c.display || 'inline'
    out.trigger = c.trigger || ''
    out.confirm = c.confirm || ''
    out.fields = (c.fields || []).map(fieldFromSpec)
  } else if (type === 'table') {
    out.load = c.load || ''
    out.data_path = c.data_path || 'rows'
    out.empty = c.empty || ''
    out.select = c.select || ''
    out.select_key = c.select_key || ''
    out.auto_select = !!c.auto_select
    out.hide_empty_columns = !!c.hide_empty_columns
    out.columns = (c.columns || []).map((col) => ({
      key: col.key || '', label: col.label || '', format: col.format || '',
      width: col.width || '', min_width: col.min_width || '',
      warn_at: col.warn_at || '', danger_at: col.danger_at || '',
    }))
  } else if (type === 'text') {
    out.load = c.load || ''
    out.key = c.key || ''
    out.plain = c.plain !== false
    out.hide_when_empty = c.hide_when_empty !== false
  } else if (type === 'actions') {
    out.items = (c.items || []).map((it) => ({ label: it.label || '', op: it.op || '', confirm: it.confirm || '' }))
  } else if (type === 'fs') {
    const pfs = c.path_from_sel
    out.path_from_sel = typeof pfs === 'string' ? pfs : ((pfs && pfs.field) || '')
  } else if (type === 'console') {
    out.load = c.load || ''
    out.submit = c.submit || ''
    out.submit_text = c.submit_text || '执行'
    out.result_path = c.result_path || ''
    out.result_title = c.result_title || ''
    out.empty = c.empty || ''
    out.fields = (c.fields || []).map(fieldFromSpec)
  }
  return out
}

function applySpec(spec) {
  const kind = spec.kind || form.kind || 'agent'
  const base = defaultForm(kind)
  const p = spec.plugin || {}
  form.kind = kind
  form.plugin = Object.assign(base.plugin, {
    id: p.id || '', name: p.name || '', version: p.version || base.plugin.version,
    arch: p.arch || base.plugin.arch, type: p.type || base.plugin.type,
    category: p.category || base.plugin.category, description: p.description || '',
    publisher: p.publisher || '', license: p.license || base.plugin.license,
    host_min: p.host_min || base.plugin.host_min, changelog: p.changelog || base.plugin.changelog,
    default_enabled: !!p.default_enabled,
    tags: Array.isArray(p.tags) ? [...p.tags] : [],
    keywords: Array.isArray(p.keywords) ? [...p.keywords] : [],
  })
  const req = spec.requirements || {}
  form.requirements = {
    background: req.background || '', goal: req.goal || '', users: req.users || '',
    inputs: req.inputs || '', outputs: req.outputs || '', non_goals: req.non_goals || '',
    constraints: req.constraints || '', acceptance: req.acceptance || '',
    scenarios: Array.isArray(req.scenarios) ? [...req.scenarios] : [],
  }
  const caps = spec.capabilities || {}
  form.capabilities = {
    root_call: !!caps.root_call, background: !!caps.background,
    persist_data: !!caps.persist_data, stream: !!caps.stream,
  }
  form.ops = Array.isArray(spec.ops) && spec.ops.length ? spec.ops.map(opFromSpec) : [baseOp()]
  const ui = spec.ui || {}
  let navId = ui.nav_id || 'main'
  let navLabel = ui.nav_label || '功能'
  let navCards = []
  if (Array.isArray(ui.nav) && ui.nav.length) {
    const tabs = ui.nav.filter((t) => t && typeof t === 'object')
    const first = tabs.length ? tabs[0] : {}
    navId = first.id || navId
    navLabel = first.label || navLabel
    tabs.forEach((t) => {
      if (Array.isArray(t.cards)) navCards = navCards.concat(t.cards)
    })
    if (tabs.length > 1 && !replay.active) ElMessage.warning('当前表单只编辑单页签，其余页签的卡片已合并展示；保存前请留意页签结构')
  } else if (Array.isArray(ui.cards)) {
    navCards = ui.cards
  }
  form.ui = {
    order: ui.order || base.ui.order,
    category: ui.category || base.ui.category,
    title: ui.title || '',
    nav_id: navId,
    nav_label: navLabel,
    cards: navCards.length ? navCards.map(cardFromSpec) : [baseCard()],
  }
  form.sourceCode = typeof spec.source === 'string' ? spec.source : ''
  const ver = spec.verification || {}
  form.verification = {
    notes: ver.notes || '',
    scenarios: (ver.scenarios || []).map((sc) => ({
      name: sc.name || '', expected: sc.expected || '',
      steps: Array.isArray(sc.steps) ? [...sc.steps] : [],
    })),
  }
}

function setPreview(data) {
  preview.value = { spec: data.spec, analysis: data.analysis, files: data.files || [] }
  const files = preview.value.files || []
  const doc = files.find((f) => String(f.path || '').endsWith('/docs/01-requirements.md'))
  detailPanels.value = doc ? [doc.path] : []
}

async function goStep(i) {
  if (i === step.value) return
  if (i > 0 && step.value === 0) {
    if (!(await validateMeta(true))) return
  }
  step.value = i
}

function newProject() {
  if (!hasDraft.value) { resetForm(); return }
  ElMessageBox.confirm('新建会清空当前表单，未保存的内容将丢失。', '新建插件 IDE 项目', { type: 'warning' })
    .then(async () => { await flushEvents(); resetForm() })
    .catch(() => {})
}
function resetForm() {
  stopReplay()
  clearPendingEdit()
  clearReplayTimer()
  eventQueue = []
  historyCount.value = 0
  history.projectId = 0
  const kind = form.kind || 'agent'
  projectId.value = 0
  resetConversation()
  suppressTracking = true
  Object.assign(form, defaultForm(kind))
  projectName.value = ''
  preview.value = null
  detailPanels.value = []
  errorMsg.value = ''
  step.value = 0
  ++pipelineSelectionRequest
  pipeline.job = null
  pipeline.running = false
  pipeline.error = ''
  pipeline.intent = ''
  pipeline.syncedJobId = 0
  pipelinePoll.stop()
  if (metaRef.value) metaRef.value.clearValidate()
  suppressTracking = false
  resetTrackingBaseline()
}

// ---- 分析/保存/下载 ----
function setErr(e, prefix) {
  const msg = (e && e.message) || String(e || '未知错误')
  errorMsg.value = prefix ? prefix + '：' + msg : msg
}

async function analyze(showOk = true) {
  if (!(await validateMeta(true))) return false
  await flushEvents()
  analyzing.value = true
  errorMsg.value = ''
  try {
    const r = await Api.post('/api/v1/plugin-ide/analyze', { spec: buildSpec() })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '生成失败')
    const data = r.data || {}
    setPreview(data)
    await recordEvent('project.analyze', '生成预览', {
      ok: true,
      warning_count: ((data.analysis && data.analysis.warnings) || []).length,
      files_count: (data.files || []).length,
    })
    if (showOk) ElMessage.success('已生成需求分析、设计/验证规划与模板预览')
    return true
  } catch (e) {
    setErr(e, '校验或生成失败')
    if (showOk) ElMessage.error(errorMsg.value)
    return false
  } finally {
    analyzing.value = false
  }
}

async function loadSkeleton() {
  if (!(await validateMeta(true))) return
  analyzing.value = true
  errorMsg.value = ''
  try {
    const r = await Api.post('/api/v1/plugin-ide/analyze', { spec: buildSpec(false) })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '生成骨架失败')
    const files = (r.data && r.data.files) || []
    const cpp = files.find((f) => /\/[^/]+\.cpp$/.test(f.path || ''))
    if (!cpp) throw new Error('没有生成 C++ 源码')
    form.sourceCode = cpp.content || ''
    await recordEvent('ui.load_skeleton', '载入源码骨架', { file: cpp.path || '' },
      { spec: buildSpec(), resetBaseline: true })
    ElMessage.success('已载入当前骨架，可在此基础上补充业务逻辑')
  } catch (e) {
    setErr(e, '载入骨架失败')
    ElMessage.error(errorMsg.value)
  } finally {
    analyzing.value = false
  }
}

async function saveProject(opts = {}) {
  if (!canWrite.value) {
    ElMessage.warning('需要 plugin.publish 或 plugin.write 权限')
    return false
  }
  if (!opts.skipValidate && !(await validateMeta(true))) return false
  const wasNew = !projectId.value
  await flushEvents()
  saving.value = true
  errorMsg.value = ''
  try {
    const a = await Api.post('/api/v1/plugin-ide/analyze', { spec: buildSpec() })
    if (!a || a.ok !== true) throw new Error((a && a.error) || 'spec 校验失败')
    setPreview(a.data || {})
    const spec = (a.data && a.data.spec) || buildSpec()
    const name = String(projectName.value || '').trim() ||
      ((spec.plugin && (spec.plugin.name || spec.plugin.id)) || '未命名插件')
    let r
    if (projectId.value) {
      r = await Api.patch('/api/v1/plugin-ide/projects/' + projectId.value,
        { project_name: name, spec, step: step.value })
    } else {
      r = await Api.post('/api/v1/plugin-ide/projects',
        { project_name: name, spec, step: step.value })
    }
    if (!r || r.ok !== true) throw new Error((r && r.error) || '保存失败')
    const newId = r.data.id
    projectId.value = newId
    projectName.value = r.data.project_name || name
    historyCount.value = wasNew ? 1 : historyCount.value + 1
    resetTrackingBaseline()
    if (!opts.quiet) ElMessage.success('草稿已保存（#' + projectId.value + '），可随时下载项目包')
    return true
  } catch (e) {
    setErr(e, '保存失败')
    if (!opts.quiet) ElMessage.error(errorMsg.value)
    return false
  } finally {
    saving.value = false
  }
}


function downloadById(id) {
  if (!id) return
  window.open('/api/v1/plugin-ide/projects/' + id + '/download', '_blank')
}
async function downloadProject() {
  if (!projectId.value) {
    ElMessage.warning('请先保存草稿再下载项目包')
    return
  }
  await flushEvents()
  downloading.value = true
  downloadById(projectId.value)
  historyCount.value += 1
  ElMessage.success('已开始下载项目包，请查看浏览器下载列表')
  setTimeout(() => { downloading.value = false }, 800)
}
function riskType(risk) {
  if (risk === 'high') return 'danger'
  if (risk === 'medium') return 'warning'
  return 'success'
}

// ---- 项目列表抽屉 ----
const projects = reactive({
  open: false, loading: false, error: '', items: [], total: 0, page: 1, pageSize: 10,
  q: '', kind: '',
})
async function loadProjects() {
  projects.loading = true
  projects.error = ''
  try {
    const qs = new URLSearchParams()
    qs.set('page', String(projects.page))
    qs.set('page_size', String(projects.pageSize))
    if (projects.q.trim()) qs.set('q', projects.q.trim())
    if (projects.kind) qs.set('kind', projects.kind)
    const r = await Api.get('/api/v1/plugin-ide/projects?' + qs.toString())
    if (!r || r.ok !== true) throw new Error((r && r.error) || '查询项目失败')
    const d = r.data || {}
    projects.items = d.items || []
    projects.total = d.total || 0
  } catch (e) {
    projects.error = e.message || String(e)
  } finally {
    projects.loading = false
  }
}
function openProjects() {
  projects.open = true
  projects.page = 1
  loadProjects()
}
function searchProjects() {
  projects.page = 1
  loadProjects()
}
function onProjectPage(p) {
  projects.page = p
  loadProjects()
}
async function openProject(id) {
  await flushEvents()
  projects.loading = true
  projects.error = ''
  try {
    const r = await Api.get('/api/v1/plugin-ide/projects/' + id)
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取项目失败')
    const d = r.data || {}
    stopReplay()
    clearPendingEdit()
    eventQueue = []
    suppressTracking = true
    applySpec(d.spec || {})
    if (projectId.value !== (d.id || id)) resetConversation()
    projectId.value = d.id || id
    await loadConversation()
    projectName.value = d.project_name || ''
    historyCount.value = Number(d.history_count) || 0
    setPreview({ spec: d.spec || {}, analysis: d.analysis || {}, files: d.files || [] })
    step.value = 0
    errorMsg.value = ''
    await nextTick()
    suppressTracking = false
    resetTrackingBaseline()
    projects.open = false
    ElMessage.success('已载入项目：' + (projectName.value || ('#' + projectId.value)))
    return d
  } catch (e) {
    projects.error = e.message || String(e)
  } finally {
    projects.loading = false
  }
}
async function removeProject(row) {
  try {
    await ElMessageBox.confirm('确定删除草稿「' + (row.project_name || ('#' + row.id)) + '」？',
      '删除 IDE 项目', { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    const r = await Api.del('/api/v1/plugin-ide/projects/' + row.id)
    if (r && r.ok !== true) throw new Error(r.error || '删除失败')
    ElMessage.success('已删除草稿')
    if (projectId.value === row.id) {
      stopReplay()
      clearPendingEdit()
      eventQueue = []
      projectId.value = 0
      preview.value = null
      historyCount.value = 0
      if (history.projectId === row.id) history.open = false
      resetTrackingBaseline()
    }
    await loadProjects()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}

async function openFeedbackRoute() {
  const q = route.query
  const reviewId = Number(q.feedback || 0), pid = Number(q.project || 0)
  if (!reviewId || !pid || !q.review_kind || !q.review_plugin) return null
  try {
    const base = '/api/v1/plugins/' + encodeURIComponent(q.review_kind) + '/' + encodeURIComponent(q.review_plugin)
    const [reviews, choices] = await Promise.all([
      Api.get(base + '/reviews?review_id=' + reviewId), Api.get(base + '/feedback-projects'),
    ])
    const project = choices?.data?.find(p => p.id === pid)
    const review = reviews?.items?.find(r => r.id === reviewId && r.content?.trim() && r.status !== 'hidden')
    if (!project || !review) throw new Error('反馈或关联项目不可用，请返回插件评论重试')
    const d = await openProject(pid)
    if (!d) throw new Error('无法打开反馈关联项目')
    const version = d.spec?.plugin?.version || ''
    feedbackDraft.value = { project: pid, review, base: version, updated: d.updated_ms, target: project.session_target }
    await loadFeedbackAnalysisHistory()
    pipeline.intent = review.content
    const ver = version.match(/^([0-9]+)[.]([0-9]+)[.]([0-9]+)/)
    pipeline.fix_version = ver ? ver[1] + '.' + ver[2] + '.' + (Number(ver[3]) + 1) : ''
    return project.session_target || null
  } catch (e) {
    feedbackError.value = e.message || String(e)
    return null
  }
}
onMounted(() => {
  if (!form.plugin.id && !form.plugin.name) Object.assign(form.plugin, defaultPlugin(form.kind))
  loadHosts()
  loadTaxonomy().catch(() => null)
  Promise.all([fetchSavedTarget(), openFeedbackRoute()]).then(([saved, original]) => {
    if (original && (saved?.devid !== original.devid || saved?.agent !== original.agent)) saved = original
    if (saved) {
      ideTarget.devid = saved.devid
      ideTarget.agent = saved.agent
      ideTarget.model = saved.model || ''
      ideTarget.mode = saved.mode || ''
      ideTarget.permission_mode = saved.permission_mode || ''
    }
    return loadIdeTargets(saved ? saved.devid : '')
  })
  if (route.query.feedback) return
  const savedJobId = Number(route.query.job || localStorage.getItem(pipelineJobKey.value) || 0)
  const selection = savedJobId ? selectPipelineTask({ id: savedJobId }, true) : Promise.resolve(false)
  const initialRequest = pipelineSelectionRequest
  Promise.all([selection, loadPipelineTasks()]).then(([found]) => {
    if (found || initialRequest !== pipelineSelectionRequest) return
    const active = pipeline.tasks.find(j => ['queued', 'running'].includes(j.status))
    if (active) selectPipelineTask(active, true)
  })
})

onBeforeUnmount(() => {
  resetConversation()
  clearPendingEdit()
  clearReplayTimer()
  flushEvents()
})
</script>

<style scoped>
.feedback-context { margin: 10px 0; }
.feedback-copy { white-space: pre-wrap; overflow-wrap: anywhere; }
.feedback-images { display: flex; gap: 8px; flex-wrap: wrap; }
.feedback-image-wrap { position: relative; display: inline-block; max-width: min(100%, 360px); max-height: 260px; line-height: 0; }
.feedback-image { display: block; max-width: 100%; max-height: 260px; object-fit: contain; border: 1px solid var(--el-border-color); border-radius: 4px; }
.feedback-image-overlay { position: absolute; inset: 0; width: 100%; height: 100%; pointer-events: none; }
.feedback-analysis { margin-top: 10px; }
.feedback-analysis-result { margin-top: 10px; }
.feedback-analysis-result :deep(.el-card__header) { padding: 8px 12px; font-size: 13px; }
.feedback-analysis-result :deep(.el-card__body) { padding: 10px 12px; }
.feedback-analysis-text { white-space: pre-wrap; word-break: break-word; overflow-wrap: anywhere; margin: 0; min-width: 0; font-size: 12px; line-height: 1.55; }
.feedback-confirm-status { margin-top: 10px; }
.feedback-confirm-status :deep(.el-descriptions__label) { white-space: nowrap; width: 88px; }
@media (max-width: 599px) {
  .feedback-analysis-result :deep(.el-card__body) { padding: 8px 10px; }
  .feedback-analysis-text { font-size: 11px; line-height: 1.45; }
  .feedback-confirm-status :deep(.el-descriptions__label) { width: 64px; }
}
.feedback-confirm-row { display: flex; gap: 12px; align-items: center; flex-wrap: wrap; margin-top: 10px; }
.plugin-ide { display: flex; flex-direction: column; gap: 12px; min-width: 0; }
.ide-top { display: flex; align-items: flex-start; gap: 12px; flex-wrap: wrap; }
.ide-top-text { flex: 1 1 320px; min-width: 0; }
.ide-top-text h3 { margin: 0 0 4px; font-size: 16px; }
.ide-top-actions { display: flex; gap: 8px; flex-wrap: wrap; }
.ide-alert { margin: 0; }
.ide-card { border-radius: 8px; }
.ide-card-head { display: flex; align-items: baseline; gap: 8px; flex-wrap: wrap; }
.ide-ai-actions { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-top: 8px; }
.ide-ai-actions .muted { margin-left: 2px; }
.ide-ai-alert { margin-top: 8px; }

.host-tabs :deep(.el-tabs__header) { margin-bottom: 10px; }
.host-tabs :deep(.el-tabs__item) { font-size: 14px; }
.host-pane-head { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.host-desc :deep(.el-descriptions__table) { table-layout: fixed; }
.host-desc :deep(.el-descriptions__label) { white-space: nowrap; word-break: keep-all; }
.host-desc :deep(.el-descriptions__content) { white-space: normal; word-break: break-word; overflow-wrap: anywhere; }
.host-desc .mono { font-size: 12px; }
.host-desc :deep(.el-tag) { height: auto; line-height: 1.5; padding-top: 2px; padding-bottom: 2px; white-space: normal; word-break: break-word; max-width: 100%; }
.host-note { font-size: 12px; line-height: 1.5; color: var(--el-text-color-regular); }
.ide-tag { margin: 2px 4px 2px 0; }
.ide-steps { margin: 4px 0; }
.step-link { cursor: pointer; }
.step-link:hover { color: var(--el-color-primary); }
.step-link.current { cursor: default; }
.ide-form { display: block; min-width: 0; }
.ide-section { border: 1px solid var(--el-border-color-lighter); border-radius: 8px; padding: 12px; margin-bottom: 12px; }
.ide-sec-title { font-weight: 600; margin-bottom: 8px; }
.ide-sec-row { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap; margin-bottom: 8px; }
.ide-sec-row .ide-sec-title { margin-bottom: 0; }
.form-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(220px, 1fr)); gap: 0 12px; }
.form-span { grid-column: 1 / -1; }
.field-hint { font-size: 12px; line-height: 1.4; color: var(--el-text-color-secondary); margin-top: 2px; }
.w-full { width: 100%; }
.w120 { width: 120px; }
.w140 { width: 140px; }
.w220 { width: 220px; }
.col-num { width: 170px; }
.op-card { margin-bottom: 10px; border-radius: 8px; }
.ide-unit-head { display: flex; align-items: center; justify-content: space-between; gap: 8px; }
.sub-list { margin-top: 8px; border-top: 1px dashed var(--el-border-color-lighter); padding-top: 8px; }
.sub-head { display: flex; align-items: center; justify-content: space-between; font-size: 13px; margin-bottom: 6px; }
.sub-row { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-bottom: 6px; }
.sub-spacer { flex: 1; }
.field-row { border: 1px solid var(--el-border-color-lighter); border-radius: 6px; padding: 8px; margin-bottom: 8px; }
.preview-head { margin-top: 4px; }
.preview-desc { margin-bottom: 10px; }
.ide-collapse { margin-top: 8px; }
.file-title { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.ide-source-edit { display: block; margin-top: 6px; }
.ide-source-edit :deep(.el-textarea__inner) {
  font-family: var(--el-font-family-mono, monospace);
  font-size: 12px;
  line-height: 1.5;
}
.ide-code {
  margin: 0;
  padding: 10px;
  border-radius: 6px;
  background: var(--el-fill-color-light);
  font-family: var(--el-font-family-mono, monospace);
  font-size: 12px;
  line-height: 1.55;
  white-space: pre-wrap;
  word-break: break-word;
}
.analysis-block { display: flex; flex-direction: column; gap: 8px; }
.analysis-title { font-weight: 600; margin-top: 4px; }
.analysis-list { margin: 0; padding-left: 18px; line-height: 1.7; }
.ide-actions {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  padding: 10px 0 2px;
  border-top: 1px solid var(--el-border-color-lighter);
}
.spacer { flex: 1; }
.ide-download-hint { font-size: 12px; }
.muted { color: var(--el-text-color-secondary); font-size: 12px; }
.mono { font-family: var(--el-font-family-mono, monospace); }
.proj-bar { display: flex; gap: 8px; flex-wrap: wrap; margin-bottom: 10px; }
.proj-search { flex: 1 1 200px; }
.proj-kind { width: 130px; }
.proj-table { width: 100%; }
.list-pager { display: flex; justify-content: flex-end; margin-top: 10px; }
.ide-replay-banner { border-left: 4px solid var(--el-color-warning); }
.replay-actions { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-top: 6px; }
.replay-actions .el-button { margin-left: 0; }
.plugin-ide.replaying .ide-top,
.plugin-ide.replaying .ide-card,
.plugin-ide.replaying .ide-steps,
.plugin-ide.replaying .ide-form,
.plugin-ide.replaying .ide-actions,
.plugin-ide.replaying .ide-download-hint,
.plugin-ide.replaying .ide-alert:not(.ide-replay-banner) { pointer-events: none; opacity: .72; }
.hist-wrap { display: flex; flex-direction: column; gap: 10px; min-width: 200px; }
.hist-summary :deep(.el-descriptions__table) { table-layout: fixed; }
.hist-summary :deep(.el-descriptions__content),
.hist-desc :deep(.el-descriptions__content) { white-space: normal; word-break: break-word; overflow-wrap: anywhere; }
.hist-replay-bar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.hist-replay-bar .el-button { margin-left: 0; }
.hist-speed { width: 90px; }
.hist-replay-status { margin-left: auto; }
.hist-toolbar { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.hist-table { width: 100%; }
.hist-op { display: flex; flex-direction: column; gap: 2px; min-width: 0; }
.hist-title { font-weight: 500; word-break: break-word; }
.hist-tags { display: flex; gap: 4px; flex-wrap: wrap; }
.hist-table :deep(.hist-row-current td) { background: var(--el-color-warning-light-9) !important; }
.hist-table :deep(.hist-row-selected td) { background: var(--el-color-primary-light-9); }
.hist-detail { border-radius: 8px; }
.hist-detail :deep(.el-card__body) { display: flex; flex-direction: column; gap: 8px; }
.hist-desc :deep(.el-descriptions__label) { white-space: nowrap; word-break: keep-all; }
.hist-sub-title { font-weight: 600; margin-top: 6px; }
.hist-line { font-size: 12px; line-height: 1.6; white-space: normal; word-break: break-word; overflow-wrap: anywhere; }
.hist-diff-list { display: flex; flex-direction: column; gap: 6px; }
.hist-diff-row { border: 1px solid var(--el-border-color-lighter); border-radius: 6px; padding: 6px 8px; }
.hist-diff-head { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.hist-diff-path { font-size: 12px; word-break: break-all; }
.hist-diff-val { margin-top: 4px; font-size: 12px; line-height: 1.6; word-break: break-word; overflow-wrap: anywhere; display: flex; gap: 6px; flex-wrap: wrap; }
.hist-before { color: var(--el-color-danger); text-decoration: line-through; }
.hist-after { color: var(--el-color-success); }
.hist-arrow { color: var(--el-text-color-secondary); }
.hist-detail-actions { display: flex; gap: 8px; flex-wrap: wrap; margin-top: 6px; }
.hist-snapshot { font-size: 11px; }
.target-row { display: grid; grid-template-columns: repeat(auto-fit, minmax(220px, 1fr)); gap: 0 12px; align-items: start; }
.target-row :deep(.el-form-item) { margin-bottom: 10px; }
.target-row .w-full { width: 100%; }
.opt-meta { margin-left: 8px; font-size: 12px; }
.target-desc { margin: 8px 0; }
.target-desc :deep(.el-descriptions__table) { table-layout: fixed; }
.target-desc :deep(.el-descriptions__content) { white-space: normal; word-break: break-word; overflow-wrap: anywhere; }
.target-drawer-foot { display: flex; align-items: center; gap: 12px; flex-wrap: wrap; }
.target-drawer-foot .muted { flex: 1 1 220px; }
.pipeline-form { margin: 0; padding: 0; }
.ide-focus-mode > :not(.ide-conversation) { display: none; }
.ide-focus-mode { height: 100%; min-height: 100%; }
.ide-focus-mode .ide-conversation { display: flex; flex: 1 1 auto; min-height: 100%; flex-direction: column; }
.ide-focus-mode .ide-conversation :deep(.el-card__body) { display: flex; flex: 1; flex-direction: column; }
.ide-focus-mode .ide-chat-composer { margin-top: auto; padding-top: 12px; }
.ide-chat-messages { display: flex; flex-direction: column; gap: 12px; padding: 4px; }
.ide-chat-evidence { margin: 6px 0; padding-inline-start: 20px; overflow-wrap: anywhere; }
.ide-chat-msg { max-width: min(86%, 860px); }
.ide-chat-msg.is-user { align-self: flex-end; }
.ide-chat-msg.is-assistant, .ide-chat-msg.is-system { align-self: flex-start; }
.ide-chat-role { color: var(--el-text-color-secondary); font-size: 12px; margin-bottom: 4px; }
.ide-chat-bubble { border: 1px solid var(--el-border-color-lighter); border-radius: 10px; padding: 10px 12px; background: var(--el-fill-color-lighter); }
.ide-chat-msg.is-user .ide-chat-bubble { background: var(--el-color-primary-light-9); }
.ide-chat-text { white-space: pre-wrap; word-break: break-word; overflow-wrap: anywhere; line-height: 1.6; }
.ide-chat-images, .ide-chat-drafts { display: flex; gap: 8px; flex-wrap: wrap; margin-top: 8px; }
.ide-chat-image, .ide-chat-draft img { width: 120px; height: 88px; object-fit: contain; border: 1px solid var(--el-border-color); border-radius: 6px; background: #fff; }
.ide-chat-draft { position: relative; line-height: 0; }
.ide-chat-draft .el-button { position: absolute; top: -8px; right: -8px; }
.ide-chat-composer { margin-top: 12px; }
.ide-chat-actions, .spec-drawer-actions { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; margin-top: 8px; }
.ide-chat-actions .spacer, .ide-card-head .spacer { flex: 1; }
.spec-drawer-hint { line-height: 1.6; margin-bottom: 12px; }
.spec-drawer-form { padding-bottom: 16px; }

.pipeline-opts { display: flex; gap: 12px; flex-wrap: wrap; align-items: flex-start; }
.pipeline-opts :deep(.el-form-item) { margin-bottom: 10px; }
.pipeline-opts .w140 { width: 140px; }
.pipeline-opts .w220 { width: 220px; }
.deploy-devids-item { flex: 1 1 260px; min-width: 200px; }
.pipeline-job { display: flex; flex-direction: column; gap: 8px; margin-top: 10px; }
.pipe-table { width: 100%; }
.pipe-line { font-size: 12px; line-height: 1.6; white-space: normal; word-break: break-word; overflow-wrap: anywhere; }
.pipe-error { color: var(--el-color-danger); font-size: 12px; line-height: 1.6; white-space: normal; word-break: break-word; overflow-wrap: anywhere; }
.pipe-result-val { font-size: 12px; white-space: normal; word-break: break-all; }
.pipeline-result { margin-top: 4px; }
.prompt-wrap { display: flex; flex-direction: column; gap: 10px; min-width: 0; }
.prompt-bar { display: flex; gap: 8px; flex-wrap: wrap; align-items: center; margin-bottom: 10px; }
.prompt-stage { width: 170px; }
.prompt-status { width: 120px; }
.prompt-table { width: 100%; }
.prompt-stat { font-size: 12px; line-height: 1.4; }
.prompt-ops { display: flex; gap: 4px; flex-wrap: wrap; }
.prompt-ops .el-button { margin-left: 0; }
.iterate-hint { margin-left: 8px; }
@media (max-width: 599px) {
  .ide-conversation { --el-card-padding: 14px; }
  .ide-chat-actions .muted { order: 1; flex-basis: 100%; }
  .target-row { grid-template-columns: 1fr; }
  .pipeline-opts .el-form-item { flex: 1 1 100%; }
  .pipeline-opts .w140, .pipeline-opts .w220 { width: 100%; }
  .prompt-stage, .prompt-status { width: 100%; }
  .prompt-bar .spacer { display: none; }
  .prompt-ops .el-button { flex: 1 1 auto; }
  .iterate-hint { margin-left: 0; flex: 1 1 100%; }
  .hist-replay-status { margin-left: 0; flex: 1 1 100%; }
  .ide-top-actions { width: 100%; }
  .ide-top-actions .el-button { flex: 1; margin-left: 0; }
  .form-grid { grid-template-columns: 1fr; }
  .w120, .w140, .w220, .col-num, .proj-kind { width: 100%; }
  .ide-actions .spacer { display: none; }
  .ide-actions .el-button { flex: 1 1 auto; margin-left: 0; }
  .ide-code { font-size: 11px; }
  .ide-ai-actions .el-button { flex: 1 1 auto; margin-left: 0; }
  .ide-ai-actions .muted { flex: 1 1 100%; margin-left: 0; }
}
</style>
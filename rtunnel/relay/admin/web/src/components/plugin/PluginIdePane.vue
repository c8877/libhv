<template>
  <div class="plugin-ide">
    <div class="ide-top">
      <div class="ide-top-text">
        <h3>插件 IDE</h3>
        <div class="muted">
          Agent / Relay / Client 三类宿主统一框架。填写表单即可生成需求分析、功能模型、设计方案、
          实现验证规划、模板源码和接入脚本，保存后可下载到本地交给编程 Agent 继续实现。
        </div>
      </div>
      <div class="ide-top-actions">
        <el-button @click="openProjects">我的项目</el-button>
        <el-button @click="newProject">新建</el-button>
        <el-button type="primary" :disabled="!canWrite" :loading="saving" @click="saveProject">
          保存草稿
        </el-button>
      </div>
    </div>

    <el-alert v-if="!canWrite" type="info" :closable="false" show-icon class="ide-alert"
              title="当前账号没有 plugin.publish / plugin.write 权限：可以填写表单并生成预览，但不能保存草稿；下载项目包需要是项目所有者或管理员" />
    <el-alert v-if="errorMsg" type="error" :title="errorMsg" show-icon class="ide-alert"
              @close="errorMsg = ''" />

    <!-- 三类宿主框架（仅第一步展示，避免后续步骤重复占屏） -->
    <el-card v-if="step === 0" shadow="never" class="ide-card">
      <template #header>
        <div class="ide-card-head">
          <span>三类宿主插件框架</span>
          <span class="muted">切换宿主自动调整默认元数据与能力边界</span>
        </div>
      </template>
      <div class="kind-row">
        <span class="kind-label">宿主类型</span>
        <el-segmented v-model="form.kind" :options="hostOptions" class="kind-seg" @change="onKindChange" />
      </div>
      <AsyncState :loading="hostsLoading" :error="hostsError" :empty="!hosts.length"
                  empty-text="暂无宿主框架目录" retryable @retry="loadHosts">
        <div class="host-grid">
          <el-card v-for="h in hosts" :key="h.kind" shadow="never" class="host-item"
                   :class="{ active: h.kind === form.kind }">
            <div class="host-title">
              <span>{{ h.name }}</span>
              <el-tag size="small" :type="h.kind === form.kind ? 'primary' : 'info'">{{ h.kind }}</el-tag>
            </div>
            <el-descriptions :column="1" size="small" border label-width="82px" class="host-desc">
              <el-descriptions-item label="宿主">{{ h.host }}</el-descriptions-item>
              <el-descriptions-item label="源码目录"><span class="mono">{{ h.source_dir }}</span></el-descriptions-item>
              <el-descriptions-item label="产物"><span class="mono">{{ h.artifact }}</span></el-descriptions-item>
              <el-descriptions-item label="插件目录"><span class="mono">{{ h.plugin_dir }}</span></el-descriptions-item>
              <el-descriptions-item label="数据目录"><span class="mono">{{ h.data_dir }}</span></el-descriptions-item>
              <el-descriptions-item label="安装">{{ h.install }}</el-descriptions-item>
              <el-descriptions-item label="调用">{{ h.call }}</el-descriptions-item>
              <el-descriptions-item label="权限">
                <el-tag v-for="p in (h.permissions || [])" :key="p" size="small" class="ide-tag">{{ p }}</el-tag>
              </el-descriptions-item>
              <el-descriptions-item label="发布">{{ h.publish }}</el-descriptions-item>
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
            <div class="host-foot">
              <el-button size="small" :type="h.kind === form.kind ? 'primary' : 'default'"
                         @click="selectHost(h.kind)">
                {{ h.kind === form.kind ? '当前宿主' : '选用此宿主' }}
              </el-button>
            </div>
          </el-card>
        </div>
      </AsyncState>
    </el-card>

    <el-steps :active="step" align-center finish-status="success" class="ide-steps">
      <el-step v-for="(s, i) in STEPS" :key="s">
        <template #title>
          <span class="step-link" :class="{ current: i === step }" @click="goStep(i)">{{ s }}</span>
        </template>
      </el-step>
    </el-steps>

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
          </div>
          <div class="ide-sec-row">
            <span class="muted">卡片类型：表 / 表单 / 键值信息 / 文本 / 动作组；数据绑定必须引用上一步的操作名</span>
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
              </div>
              <div class="sub-list">
                <div class="sub-head">
                  <span>列配置（{{ (card.columns || []).length }}，表格固定每页 10 行）</span>
                  <el-button size="small" link type="primary" @click="addTableColumn(card)">添加列</el-button>
                </div>
                <div v-for="(col, coli) in card.columns" :key="coli" class="sub-row">
                  <el-input v-model="col.key" placeholder="列 key" />
                  <el-input v-model="col.label" placeholder="列名" />
                  <el-select v-model="col.format" clearable placeholder="格式" class="w140">
                    <el-option v-for="f in FORMATS" :key="f" :label="f" :value="f" />
                  </el-select>
                  <span class="sub-spacer" />
                  <el-button link type="danger" @click="card.columns.splice(coli, 1)">删除</el-button>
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
            <template v-else>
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
          </el-card>
        </div>
      </template>

      <!-- 5. 生成与下载 -->
      <template v-else>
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
          <el-table-column label="操作" :width="isPhone ? 170 : 190">
            <template #default="{ row }">
              <el-button link type="primary" size="small" @click="openProject(row.id)">载入</el-button>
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
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { timeShort as fmtTime } from '@/shared/utils.js'
import { can } from '@/shared/store.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { enabledCategories, enabledTypes, loadTaxonomy, taxonomy } from '@/shared/plugin-taxonomy.js'
import AsyncState from '@/components/AsyncState.vue'

const STEPS = ['宿主与元数据', '需求分析', '功能建模 ops', '界面建模', '生成与下载']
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
]
const FALLBACK_HOSTS = [
  { kind: 'agent', name: 'Agent 插件' },
  { kind: 'relay', name: 'Relay 插件' },
  { kind: 'client', name: 'Client 插件' },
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
const hostOptions = computed(() => {
  const list = hosts.value.length ? hosts.value : FALLBACK_HOSTS
  return list.map((h) => ({ label: h.name || h.kind, value: h.kind }))
})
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
    ui: { order: d.order || 100, category: '工具', title: '', cards: [baseCard()] },
    verification: { notes: '', scenarios: [] },
  }
}

const form = reactive(defaultForm('agent'))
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
  !!(form.plugin.name || '').trim() || form.ops.length > 1 || form.ui.cards.length > 1)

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
function selectHost(kind) {
  if (form.kind === kind) return
  form.kind = kind
  onKindChange(kind)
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
    c.columns = [{ key: 'name', label: '名称', format: '' }]
    c.data_path = 'rows'
  } else if (type === 'text') {
    c.key = 'text'
    c.plain = true
    c.hide_when_empty = true
  } else if (type === 'actions') {
    c.items = [{ label: '执行', op: first, confirm: '' }]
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
  const nc = newCardForType(t)
  Object.assign(card, {
    columns: t === 'kv' ? 2 : (t === 'table' ? [{ key: 'name', label: '名称', format: '' }] : undefined),
    items: t === 'kv' ? [{ label: '名称', key: 'name', format: '' }]
      : (t === 'actions' ? [{ label: '执行', op: opOptions.value.length ? opOptions.value[0].value : '', confirm: '' }] : []),
    fields: t === 'form' ? [{ key: 'value', label: '值', type: 'text', required: false, placeholder: '', hint: '', optionsText: '' }] : [],
    submit: t === 'form' ? (opOptions.value.length ? opOptions.value[0].value : '') : card.submit,
    submit_text: t === 'form' ? '执行' : card.submit_text,
    show_result: t === 'form' ? true : card.show_result,
    result_title: t === 'form' ? '执行结果' : card.result_title,
    confirm: t === 'form' ? '' : card.confirm,
    load: (t === 'kv' || t === 'table' || t === 'text')
      ? (opOptions.value.length ? opOptions.value[0].value : '') : card.load,
    data_path: t === 'table' ? 'rows' : card.data_path,
    key: t === 'text' ? 'text' : card.key,
    plain: t === 'text' ? true : card.plain,
    hide_when_empty: t === 'text' ? true : card.hide_when_empty,
  })
  void nc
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
  card.columns.push({ key: '', label: '', format: '' })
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
function buildSpec() {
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
  const cards = form.ui.cards.map((c) => {
    const base = {
      id: String(c.id || '').trim(), type: c.type || 'kv', title: String(c.title || '').trim(),
      sub: String(c.sub || '').trim(), span: Number(c.span) || 2, refresh_ms: Number(c.refresh_ms) || 0,
    }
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
      base.columns = (c.columns || []).map((col) => {
        const x = { key: String(col.key || '').trim(), label: col.label || '' }
        if (col.format) x.format = col.format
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
    }
    return base
  })
  return {
    kind: form.kind,
    plugin,
    requirements,
    capabilities: { ...form.capabilities },
    ops,
    ui: { order: Number(form.ui.order) || 100, category: form.ui.category || '工具', title: form.ui.title || '', cards },
    verification: {
      notes: form.verification.notes || '',
      scenarios: (form.verification.scenarios || []).map((sc) => ({
        name: sc.name || '', expected: sc.expected || '',
        steps: Array.isArray(sc.steps) ? sc.steps : [],
      })),
    },
  }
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
    out.confirm = c.confirm || ''
    out.fields = (c.fields || []).map(fieldFromSpec)
  } else if (type === 'table') {
    out.load = c.load || ''
    out.data_path = c.data_path || 'rows'
    out.columns = (c.columns || []).map((col) => ({ key: col.key || '', label: col.label || '', format: col.format || '' }))
  } else if (type === 'text') {
    out.load = c.load || ''
    out.key = c.key || ''
    out.plain = c.plain !== false
    out.hide_when_empty = c.hide_when_empty !== false
  } else if (type === 'actions') {
    out.items = (c.items || []).map((it) => ({ label: it.label || '', op: it.op || '', confirm: it.confirm || '' }))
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
  form.ui = {
    order: ui.order || base.ui.order,
    category: ui.category || base.ui.category,
    title: ui.title || '',
    cards: Array.isArray(ui.cards) && ui.cards.length ? ui.cards.map(cardFromSpec) : [baseCard()],
  }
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
    .then(() => resetForm())
    .catch(() => {})
}
function resetForm() {
  const kind = form.kind || 'agent'
  Object.assign(form, defaultForm(kind))
  projectName.value = ''
  projectId.value = 0
  preview.value = null
  detailPanels.value = []
  errorMsg.value = ''
  step.value = 0
  if (metaRef.value) metaRef.value.clearValidate()
}

// ---- 分析/保存/下载 ----
function setErr(e, prefix) {
  const msg = (e && e.message) || String(e || '未知错误')
  errorMsg.value = prefix ? prefix + '：' + msg : msg
}

async function analyze(showOk = true) {
  if (!(await validateMeta(true))) return false
  analyzing.value = true
  errorMsg.value = ''
  try {
    const r = await Api.post('/api/v1/plugin-ide/analyze', { spec: buildSpec() })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '生成失败')
    setPreview(r.data || {})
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

async function saveProject() {
  if (!canWrite.value) {
    ElMessage.warning('需要 plugin.publish 或 plugin.write 权限')
    return
  }
  if (!(await validateMeta(true))) return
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
      r = await Api.patch('/api/v1/plugin-ide/projects/' + projectId.value, { project_name: name, spec })
    } else {
      r = await Api.post('/api/v1/plugin-ide/projects', { project_name: name, spec })
    }
    if (!r || r.ok !== true) throw new Error((r && r.error) || '保存失败')
    projectId.value = r.data.id
    projectName.value = r.data.project_name || name
    ElMessage.success('草稿已保存（#' + projectId.value + '），可随时下载项目包')
  } catch (e) {
    setErr(e, '保存失败')
    ElMessage.error(errorMsg.value)
  } finally {
    saving.value = false
  }
}

function downloadById(id) {
  if (!id) return
  window.open('/api/v1/plugin-ide/projects/' + id + '/download', '_blank')
}
function downloadProject() {
  if (!projectId.value) {
    ElMessage.warning('请先保存草稿再下载项目包')
    return
  }
  downloading.value = true
  downloadById(projectId.value)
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
  projects.loading = true
  projects.error = ''
  try {
    const r = await Api.get('/api/v1/plugin-ide/projects/' + id)
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取项目失败')
    const d = r.data || {}
    applySpec(d.spec || {})
    projectId.value = d.id || id
    projectName.value = d.project_name || ''
    setPreview({ spec: d.spec || {}, analysis: d.analysis || {}, files: d.files || [] })
    step.value = 0
    errorMsg.value = ''
    projects.open = false
    ElMessage.success('已载入项目：' + (projectName.value || ('#' + projectId.value)))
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
      projectId.value = 0
      preview.value = null
    }
    await loadProjects()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}

onMounted(async () => {
  await Promise.all([loadHosts(), loadTaxonomy().catch(() => null)])
  if (!form.plugin.id && !form.plugin.name) {
    const p = defaultPlugin(form.kind)
    Object.assign(form.plugin, p)
  }
})
</script>

<style scoped>
.plugin-ide { display: flex; flex-direction: column; gap: 12px; min-width: 0; }
.ide-top { display: flex; align-items: flex-start; gap: 12px; flex-wrap: wrap; }
.ide-top-text { flex: 1 1 320px; min-width: 0; }
.ide-top-text h3 { margin: 0 0 4px; font-size: 16px; }
.ide-top-actions { display: flex; gap: 8px; flex-wrap: wrap; }
.ide-alert { margin: 0; }
.ide-card { border-radius: 8px; }
.ide-card-head { display: flex; align-items: baseline; gap: 8px; flex-wrap: wrap; }
.kind-row { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; margin-bottom: 8px; }
.kind-label { font-size: 14px; color: var(--el-text-color-regular); }
.kind-seg { max-width: 100%; }
.host-desc :deep(.el-descriptions__table) { table-layout: fixed; }
.host-desc :deep(.el-descriptions__label) { white-space: nowrap; word-break: keep-all; }
.host-desc :deep(.el-descriptions__content) { white-space: normal; word-break: break-word; overflow-wrap: anywhere; }
.host-desc .mono { font-size: 12px; }
.host-desc :deep(.el-tag) { height: auto; line-height: 1.5; padding-top: 2px; padding-bottom: 2px; white-space: normal; word-break: break-word; max-width: 100%; }
.host-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(300px, 1fr)); gap: 10px; }
.host-item { border: 1px solid var(--el-border-color-lighter); border-radius: 8px; }
.host-item.active { border-color: var(--el-color-primary); box-shadow: 0 0 0 1px var(--el-color-primary) inset; }
.host-title { display: flex; align-items: center; justify-content: space-between; gap: 8px; font-weight: 600; margin-bottom: 8px; }
.host-note { font-size: 12px; line-height: 1.5; color: var(--el-text-color-regular); }
.host-foot { margin-top: 8px; display: flex; justify-content: flex-end; }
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
@media (max-width: 599px) {
  .kind-row { flex-direction: column; align-items: stretch; gap: 4px; }
  .kind-seg, .kind-seg :deep(.el-segmented__group) { width: 100%; }
  .kind-seg :deep(.el-segmented__item) { flex: 1 1 0; min-width: 0; padding-left: 6px; padding-right: 6px; }
  .ide-top-actions { width: 100%; }
  .ide-top-actions .el-button { flex: 1; margin-left: 0; }
  .host-grid { grid-template-columns: 1fr; }
  .form-grid { grid-template-columns: 1fr; }
  .w120, .w140, .w220, .proj-kind { width: 100%; }
  .ide-actions .spacer { display: none; }
  .ide-actions .el-button { flex: 1 1 auto; margin-left: 0; }
  .ide-code { font-size: 11px; }
}
</style>
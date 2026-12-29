<template>
  <div class="plg-cards" :class="{ 'plg-has-side': hasSideCards }">
    <template v-for="c in orderedCards" :key="cardKey(c)">
    <!-- 页签卡片不套外层 el-card：页签自己就是这一块的分组容器，
         页签内再渲染卡片列表，避免「卡片里再套一层带边框的大卡片」。 -->
    <div v-if="c.type === 'tabs'" v-show="showCard(c)" class="plg-tabs-wrap"
         :class="[cardSpan(c) === 2 && !hasSideCards ? 'plg-span-2' : '', 'region-' + (c.region || 'main')]">
      <div v-if="c.title || c.sub" class="plg-tabs-head">
        <span class="plg-card-t">{{ c.title || '' }}</span>
        <span v-if="c.sub" class="plg-sub">{{ c.sub }}</span>
      </div>
      <el-tabs v-model="st(c).tab" class="plg-tabs">
        <el-tab-pane v-for="t in c.tabs || []" :key="t.id || t.label" :label="t.label || t.id"
                     :name="t.id || t.label" lazy>
          <PluginCards class="plg-tabs-cards" :cards="t.cards || []" :devid="devid" :plugin-id="pluginId"
                       :is-local="isLocal" :write-ops="writeOps" :op-perms="opPerms"
                       :can-write="canWrite" :available="available" :transport="transport"
                       :fs-sys="fsSys" :fs-empty="fsEmpty" :fs-can-edit="fsCanEdit"
                       :fs-ws-url="fsWsUrl" :fs-editor-url="fsEditorUrl"
                       @loaded="forwardLoaded" @client-action="forwardClientAction" />
        </el-tab-pane>
      </el-tabs>
    </div>
    <el-card v-else v-show="showCard(c)"
             shadow="never" class="plg-card"
             :class="[cardSpan(c) === 2 && !hasSideCards ? 'plg-span-2' : '', 'region-' + (c.region || 'main')]">
      <template #header>
      <div class="plg-card-h">
        <span class="plg-card-t">{{ c.title || '' }}</span>
        <span v-if="subOf(c)" class="plg-sub">{{ selText(subOf(c)) }}</span>
        <span class="spacer" />
        <el-tag v-if="c.tag" size="small" effect="plain">{{ c.tag }}</el-tag>
        <!-- 变体：同一张表的几种数据源（TCP/UDP/UNIX），切换只换 scope 与列，不新增卡片 -->
        <el-segmented v-if="(c.variants || []).length" v-model="st(c).variant" size="small"
                      :options="variantOptions(c)" :disabled="!available"
                      @change="() => onVariant(c)" />
        <!-- 筛选：把选择值并进 load 参数，切换即重新取数（GPIO 按芯片、I2C 按总线） -->
        <el-select v-if="c.filter && c.type !== 'tree'" v-model="st(c).filter" size="small" class="plg-filter"
                   :placeholder="c.filter.placeholder || '请选择'" :disabled="!available"
                   @change="() => onFilter(c)">
          <el-option v-for="o in filterOptions(c)" :key="o.value" :label="o.label" :value="o.value" />
        </el-select>
        <!-- 关键字筛本地已加载的行：服务/进程这种几十上百行，用不着服务端搜索 -->
        <el-input v-if="c.search" v-model="st(c).q" size="small" clearable class="plg-search"
                  :placeholder="c.search.placeholder || '筛选'" @input="onSearch(c)" />
        <!-- 刷新走 trigger：复用已有订阅，只让服务端立刻重取一次，不新建连接 -->
        <span v-if="c.refresh_ms && st(c).ts" class="plg-hint plg-ts">更新于 {{ clock(st(c).ts) }}</span>
        <el-tag v-if="st(c).link === 'down'" size="small" type="warning" effect="plain">通道重连中</el-tag>
        <el-button v-if="c.collapsible || c.default_collapsed !== undefined" link size="small"
                   @click="st(c).collapsed = !st(c).collapsed">
          {{ st(c).collapsed ? (c.expand_text || '展开') : (c.collapse_text || '收起') }}
        </el-button>
        <el-button v-if="(c.load || c.type === 'chart') && c.type !== 'console' && !c.no_refresh && !(c.type === 'tree' && !st(c).started)" size="small"
                   :loading="st(c).loading" @click="onRefresh(c)">刷新</el-button>
      </div>
      </template>

      <!-- 状态筛选条：服务按运行/自启状态分组，比在下拉里选更直接 -->
      <div v-if="c.facets && c.facets.length" class="plg-facets">
        <div v-for="f in c.facets" :key="f.key" class="plg-facet">
          <span class="plg-facet-label">{{ f.label }}</span>
          <el-radio-group v-model="st(c).facets[f.key]" size="small" @change="() => onFacet(c)">
            <el-radio-button v-for="o in f.options" :key="o.value" :label="o.value">{{ o.label }}</el-radio-button>
          </el-radio-group>
        </div>
      </div>

      <!-- 同一 op/参数的卡片会共享一次请求：错误只在第一张卡片上报一次，别刷屏 -->
      <el-alert v-if="showErr(c)" type="error" :closable="false" show-icon
                :title="st(c).err" :description="errHint(st(c).err)" />

      <el-collapse-transition>
      <div v-show="!st(c).collapsed" v-loading="st(c).loading && c.type !== 'harness_chat'" class="plg-card-body">
        <template v-if="c.type === 'harness_chat'">
          <div class="plg-harness">
            <aside v-if="!isPhone" class="harness-side">
              <div class="harness-brand">
                <span class="harness-brand-mark">◈</span> {{ chatBrand(c) }} <b>{{ chatBrandTag(c) }}</b>
              </div>
              <el-button class="harness-new" @click="newChatSession(c)">
                <el-icon><Plus /></el-icon> 新会话
              </el-button>
              <div class="harness-side-head">
                <span>最近会话</span>
                <span>{{ chatSessions(c).length }}/{{ chatTotal(c) }}</span>
              </div>
              <div class="harness-sessions" v-loading="st(c).loading && !chatSessions(c).length">
                <div v-if="!chatSessions(c).length" class="harness-sess-empty">还没有历史会话，发送第一条消息后会自动保存</div>
                <div v-for="it in chatSessions(c)" :key="it.id" class="harness-sess"
                     :class="{ on: it.id === chatOf(c).currentId }" tabindex="0"
                     @click="openChatSession(c, it)" @keydown.enter.prevent="openChatSession(c, it)">
                  <div class="harness-sess-title">{{ it.title || '未命名会话' }}</div>
                  <div class="harness-sess-sub">
                    <span class="harness-ws">{{ it.workspace || 'workspace' }}</span>
                    <span>{{ agoText(it.updated_at) }}</span>
                  </div>
                </div>
              </div>
            </aside>

            <el-drawer v-if="isPhone" v-model="chatOf(c).sideOpen" direction="ltr" size="84%"
                       :with-header="false" class="harness-side-drawer">
              <div class="harness-side-drawer-body">
                <div class="harness-brand">
                  <span class="harness-brand-mark">◈</span> {{ chatBrand(c) }} <b>{{ chatBrandTag(c) }}</b>
                  <span class="spacer" />
                  <el-button text size="small" @click="chatOf(c).sideOpen = false">关闭</el-button>
                </div>
                <el-button class="harness-new" @click="newChatSession(c)">
                  <el-icon><Plus /></el-icon> 新会话
                </el-button>
                <div class="harness-side-head">
                  <span>最近会话</span>
                  <span>{{ chatSessions(c).length }}/{{ chatTotal(c) }}</span>
                </div>
                <div class="harness-sessions">
                  <div v-if="!chatSessions(c).length" class="harness-sess-empty">还没有历史会话，发送第一条消息后会自动保存</div>
                  <div v-for="it in chatSessions(c)" :key="it.id" class="harness-sess"
                       :class="{ on: it.id === chatOf(c).currentId }" tabindex="0"
                       @click="openChatSession(c, it)" @keydown.enter.prevent="openChatSession(c, it)">
                    <div class="harness-sess-title">{{ it.title || '未命名会话' }}</div>
                    <div class="harness-sess-sub">
                      <span class="harness-ws">{{ it.workspace || 'workspace' }}</span>
                      <span>{{ agoText(it.updated_at) }}</span>
                    </div>
                  </div>
                </div>
              </div>
            </el-drawer>

            <section class="harness-main">
              <div class="harness-head">
                <el-button v-if="isPhone" size="small" @click="chatOf(c).sideOpen = true">
                  <el-icon><Menu /></el-icon> 会话
                </el-button>
                <div class="harness-head-main">
                  <div class="harness-title">{{ chatOf(c).title || '新会话' }}</div>
                  <div class="harness-head-sub">
                    <span>{{ chatOf(c).workspace || chatWorkspaceLabel(c) }}</span>
                    <span v-if="chatOf(c).currentId" class="mono">{{ chatOf(c).currentId }}</span>
                    <span v-if="chatOf(c).turns">共 {{ chatOf(c).turns }} 轮</span>
                  </div>
                </div>
                <el-button size="small" :disabled="!chatConfigWritable(c)" @click="openChatConfig(c)">
                  <el-icon><Setting /></el-icon> 配置
                </el-button>
              </div>

              <div class="harness-msgs" :ref="(el) => setChatMsgsEl(c, el)"
                   v-loading="chatOf(c).loadingSession || (st(c).loading && !chatSessions(c).length)">
                <div v-if="!chatOf(c).messages.length && !chatOf(c).loadingSession" class="harness-empty">
                  <div class="harness-empty-mark">◈</div>
                  <div class="harness-empty-title">{{ chatEmptyTitle(c) }}</div>
                  <div class="harness-empty-lead">{{ chatEmptyLead(c) }}</div>
                </div>
                <div v-for="(m, i) in chatOf(c).messages" :key="i" class="harness-msg" :class="m.role">
                  <div class="harness-bubble">
                    <MarkdownView v-if="m.role === 'assistant'" :source="m.text" dense />
                    <div v-else class="harness-plain">{{ m.text }}</div>
                  </div>
                </div>
                <div v-if="chatOf(c).sending" class="harness-msg assistant">
                  <div class="harness-bubble harness-thinking">
                    <span class="dot" /><span class="dot" /><span class="dot" />
                    <span>{{ chatThinking(c) }}</span>
                  </div>
                </div>
              </div>

              <el-alert v-if="chatOf(c).sessionErr" class="harness-err" type="error" :closable="true"
                        show-icon :title="chatOf(c).sessionErr" @close="chatOf(c).sessionErr = ''" />

              <div class="harness-composer">
                <div class="harness-box">
                  <el-input v-model="chatOf(c).input" type="textarea" :autosize="{ minRows: 2, maxRows: 6 }"
                            resize="none" class="harness-input"
                            :placeholder="chatPlaceholder(c)"
                            @keydown="onChatKey(c, $event)" />
                  <div class="harness-tools">
                    <div class="harness-selects">
                      <el-select v-model="chatOf(c).model" size="small" clearable filterable allow-create
                                 default-first-option placeholder="默认模型" class="harness-sel harness-sel-model">
                        <el-option v-for="o in chatModelOptions(c)" :key="o.value" :label="o.label" :value="o.value" />
                      </el-select>
                      <el-select v-model="chatOf(c).effort" size="small" clearable placeholder="默认规格" class="harness-sel">
                        <el-option v-for="o in chatOptionsWithCurrent(c.efforts, chatOf(c).effort)" :key="o.value"
                                   :label="o.label" :value="o.value" />
                      </el-select>
                      <el-select v-if="(c.modes || []).length" v-model="chatOf(c).mode" size="small" clearable
                                 placeholder="默认工作模式" class="harness-sel">
                        <el-option v-for="o in chatOptionsWithCurrent(c.modes, chatOf(c).mode)" :key="o.value"
                                   :label="o.label" :value="o.value" />
                      </el-select>
                      <el-select v-model="chatOf(c).perm" size="small" clearable placeholder="默认权限" class="harness-sel">
                        <el-option v-for="o in chatOptionsWithCurrent(c.permissions, chatOf(c).perm)" :key="o.value"
                                   :label="o.label" :value="o.value" />
                      </el-select>
                    </div>
                    <el-button type="primary" circle class="harness-send" :loading="chatOf(c).sending"
                               :disabled="!canSendChat(c)" @click="sendChat(c)">
                      <el-icon v-if="!chatOf(c).sending"><Promotion /></el-icon>
                    </el-button>
                  </div>
                </div>
                <div class="harness-foot">
                  <span>{{ chatOf(c).currentId ? '继续历史会话' : '新会话' }}</span>
                  <span class="spacer" />
                  <span>模型/规格/工作模式/权限留空则跟随右上角配置</span>
                </div>
              </div>
            </section>
          </div>

          <el-drawer v-model="chatOf(c).cfgOpen" :title="'模型配置 · ' + chatAgent(c)" :size="isPhone ? '92%' : '460px'">
            <el-form label-position="top" class="harness-cfg" @submit.prevent>
              <el-form-item v-for="f in c.config_fields || []" :key="f.key" :label="f.label">
                <el-input v-if="f.type === 'password'" v-model="chatOf(c).cfgForm[f.key]" type="password"
                          show-password autocomplete="new-password" :placeholder="f.placeholder || ''" />
                <el-select v-else-if="f.type === 'select'" v-model="chatOf(c).cfgForm[f.key]"
                           class="harness-cfg-sel" filterable :allow-create="f.allow_create === true"
                           default-first-option :placeholder="f.placeholder || ''">
                  <el-option v-for="o in f.options || []" :key="o.value" :label="o.label" :value="o.value" />
                </el-select>
                <el-switch v-else-if="f.type === 'switch'" v-model="chatOf(c).cfgForm[f.key]" />
                <el-input v-else v-model="chatOf(c).cfgForm[f.key]" :placeholder="f.placeholder || ''" />
                <div v-if="f.hint" class="plg-hint harness-cfg-hint">{{ f.hint }}</div>
              </el-form-item>
            </el-form>
            <template #footer>
              <el-button @click="chatOf(c).cfgOpen = false">取消</el-button>
              <el-button type="primary" :loading="chatOf(c).cfgSaving"
                         :disabled="!chatConfigWritable(c)" @click="saveChatConfig(c)">保存配置</el-button>
            </template>
          </el-drawer>
        </template>
        <template v-else-if="c.type === 'kv'">
          <!-- 加载中显示骨架而不是一排「—」：一行横杠看起来像设备返回了空值 -->
          <el-skeleton v-if="st(c).loading && !st(c).data" :rows="Math.max(2, Math.ceil((c.items || []).length / kvColumns(c)))"
                       animated class="plg-skeleton" />
          <el-descriptions v-else :column="kvColumns(c)" :label-width="c.label_width || 108"
                           border size="small" class="plg-kv">
            <el-descriptions-item v-for="it in c.items || []" :key="it.key" :label="it.label" :span="it.span || 1">
              <div v-if="it.percent_of || it.format === 'progress'" class="plg-kv-prog">
                <div v-if="it.percent_of" class="plg-kv-val">
                  <span :class="{ mono: it.format === 'mono' }" :style="kvToneStyle(it)">{{ kvItemText(c, it) }}</span>
                  <span v-if="kvItemSub(c, it)" class="plg-kv-sub">/ {{ kvItemSub(c, it) }}</span>
                </div>
                <el-progress :percentage="statPct(c, it)" :stroke-width="6"
                             :color="pctColor(statPct(c, it), it)"
                             :format="() => statPct(c, it) + '%'" />
              </div>
              <template v-else>
                <span :class="{ mono: it.format === 'mono' }" :style="kvToneStyle(it)">{{ kvItemText(c, it) }}</span>
                <span v-if="kvItemSub(c, it)" class="plg-kv-sub">/ {{ kvItemSub(c, it) }}</span>
              </template>
            </el-descriptions-item>
          </el-descriptions>
        </template>

        <template v-else-if="c.type === 'table'">
          <!-- 首屏骨架：只在还没有任何数据时出现。行数与页大小对齐，
               表格出现时高度基本不跳；后续刷新一律静默，不再显示骨架。 -->
          <el-skeleton v-if="st(c).loading && !st(c).data" :rows="tableSkeletonRows(c)"
                       animated class="plg-skeleton" />
          <template v-else>
          <div class="plg-table-wrap" :class="{ 'plg-kb': (c.actions || []).length && hasAnyAction(c) }"
               :tabindex="(c.actions || []).length && hasAnyAction(c) ? 0 : undefined"
               :role="(c.actions || []).length && hasAnyAction(c) ? 'grid' : undefined"
               :aria-label="(c.actions || []).length && hasAnyAction(c)
                 ? (c.title || '表格') + '：↑↓ 选行，Enter 执行，Shift+F10 打开操作菜单'
                 : undefined"
               :aria-keyshortcuts="(c.actions || []).length && hasAnyAction(c) ? 'ArrowUp ArrowDown Enter Shift+F10' : undefined"
               :ref="(el) => setTableWrap(c, el)"
               @keydown="(e) => onTableKey(c, e)"
               @focus="onTableFocus(c)"
               @blur="(e) => onTableBlur(c, e)">
            <!-- Shift+F10 的动作菜单：锚在表格左上角，键盘用户不必去够行内按钮 -->
            <el-popover v-if="(c.actions || []).length && hasAnyAction(c)"
                        :visible="st(c).kbMenu" placement="bottom-start" :width="170" :show-arrow="false">
              <template #reference><span class="plg-kb-anchor" /></template>
              <div :ref="(el) => setKbMenu(c, el)" class="plg-kb-menu"
                   @keydown.escape.stop.prevent="closeKbMenu(c)">
                <el-button v-for="a in kbActions(c)" :key="a.label" text
                           class="plg-kb-item" :type="a.danger ? 'danger' : undefined"
                           @mousedown.prevent @click="runKbAction(c, a)">{{ a.label }}</el-button>
                <div v-if="!kbActions(c).length" class="plg-hint">这一行没有可执行的动作</div>
              </div>
            </el-popover>
          <el-table :data="pageRows(c)" size="small" stripe class="plg-table"
                    :style="phoneTableStyle(c)"
                    :default-sort="c.default_sort || undefined"
                    :highlight-current-row="!!c.select"
                    :row-class-name="({ row, rowIndex }) => tableRowClass(c, row, rowIndex)"
                    @row-click="(row, column, event) => onRowClick(c, row, event)"
                    @sort-change="(e) => onSort(c, e)">
            <template v-for="col in tableCols(c)" :key="col.key">
              <!-- 列少时用一条空白列吃掉剩余宽度，数据列保持紧凑，不会全挤到最右边 -->
              <el-table-column v-if="col.filler" label="" min-width="10" />
              <el-table-column v-else :prop="col.key" :label="col.label"
                               :width="col.key === flexKey(c) ? undefined : colW(col)"
                               :min-width="col.key === flexKey(c) ? (colMW(col) || colW(col) || 160) : (colMW(col) || 120)"
                               :sortable="col.sortable === false ? false : 'custom'"
                               :align="col.align || (col.format === 'percent' || col.format === 'progress' || col.format === 'bytes' || col.format === 'kbytes' ? 'right' : 'left')"
                               show-overflow-tooltip>
                <template #default="{ row }">
                  <el-tag v-if="col.format === 'tag'" size="small" effect="plain"
                          :type="tagType(row[col.key])">{{ fmt(row[col.key], col.format, col) }}</el-tag>
                  <el-progress v-else-if="col.format === 'progress'" class="plg-prog"
                               :percentage="pctNumber(row[col.key])" :stroke-width="6"
                               :color="pctColor(pctNumber(row[col.key]), col)"
                               :format="() => fmt(row[col.key], 'percent', col)" />
                  <!-- 管理台给设备条目起的名字：原名保留在括号里，避免改完认不出是哪一项 -->
                  <div v-else-if="col.key === '__meta' || (col.key === c.meta_key && metaOf(c, row))" class="plg-meta-cell">
                    <span>{{ metaLabel(c, row, col.key === '__meta' ? metaKeyOf(c, row) : row[col.key]) }}</span>
                    <span v-if="metaOf(c, row) && col.key !== '__meta'" class="plg-meta-raw mono">{{ fmt(row[col.key], col.format, col) }}</span>
                    <div v-if="metaNote(c, row)" class="plg-meta-note">{{ metaNote(c, row) }}</div>
                  </div>
                  <span v-else :class="{ mono: col.format === 'mono' }">{{ fmt(row[col.key], col.format, col) }}</span>
                </template>
              </el-table-column>
            </template>
            <el-table-column v-if="hasRowOps(c)" label="操作"
                             :width="actionWidth(c)" :fixed="isPhone ? false : 'right'">
              <template #default="{ row }">
                <!-- 手机上 3-5 个文字按钮会横向铺开 200px、把数据列挤出屏幕；
                     收进一个「操作」下拉，行高也不被撑大 -->
                <el-dropdown v-if="isPhone" trigger="click"
                             @command="(i) => onRowCommand(c, row, i)">
                  <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                  <template #dropdown>
                    <el-dropdown-menu>
                      <el-dropdown-item v-for="(a, i) in visibleActions(c, row)" :key="a.label" :command="i"
                                        :disabled="!opAllowed(c, a)">
                        {{ a.label }}
                      </el-dropdown-item>
                      <el-dropdown-item v-if="c.row_detail" :command="DETAIL_CMD" divided>{{ (c.row_detail.label || '详情') }}</el-dropdown-item>
                      <el-dropdown-item v-if="canEditRow(c)" :command="EDIT_CMD" :divided="!c.row_detail">编辑</el-dropdown-item>
                      <el-dropdown-item v-if="canMetaRow(c, row)" :command="META_CMD" :divided="!c.row_detail && !canEditRow(c)">标注</el-dropdown-item>
                    </el-dropdown-menu>
                  </template>
                </el-dropdown>
                <template v-else>
                  <el-button v-for="a in visibleActions(c, row)" :key="a.label" link size="small"
                             :type="a.danger ? 'danger' : 'primary'"
                             :disabled="!opAllowed(c, a)"
                             @click="runAction(c, a, row)">
                    {{ a.label }}
                  </el-button>
                  <el-button v-if="c.row_detail" link size="small" type="primary"
                             @click="onRowClick(c, row, null)">{{ (c.row_detail.label || '详情') }}</el-button>
                  <el-button v-if="canEditRow(c)" link size="small" type="primary"
                             @click="openRowEdit(c, row)">编辑</el-button>
                  <el-button v-if="canMetaRow(c, row)" link size="small" @click="openMeta(c, row)">标注</el-button>
                </template>
              </template>
            </el-table-column>
            <template #empty>
              <el-empty :description="st(c).err ? '未能读取' : emptyOf(c)" :image-size="46" />
            </template>
          </el-table>
          </div>
          <div v-if="isPhone && columnsWidth(c) > 330" class="plg-hint plg-swipe">
            左右滑动查看全部列
          </div>
          <div v-if="!canWriteCard(c) && hasAnyAction(c)" class="plg-hint plg-table-hint">
            {{ isLocal ? '本地页只读，行内操作请在管理台执行' : '需要「管理插件」权限才能执行行内操作' }}
          </div>
          <div v-if="totalOf(c) > pageSize(c)" class="plg-pager">
            <!-- 手机上省略总数、只留前后页与 3 个页码，否则 400px 宽会顶出卡片 -->
            <el-pagination :layout="isPhone ? 'prev, pager, next' : 'total, prev, pager, next'"
                           :pager-count="isPhone ? 3 : 7" :small="isPhone"
                           :total="totalOf(c)" :page-size="pageSize(c)" :current-page="st(c).page"
                           @current-change="(p) => onPage(c, p)" />
          </div>
          </template>
        </template>

        <template v-else-if="c.type === 'tree'">
          <!-- 目录统计：快照是扁平节点（d=相对层级），一次只展示直接子目录，点目录重新以该目录为根取数 -->
          <el-form inline size="small" class="plg-console-bar plg-tree-bar" @submit.prevent>
            <el-form-item v-if="c.filter">
              <el-select v-model="st(c).filter" size="small" class="plg-filter"
                         :placeholder="c.filter.placeholder || '选择挂载点'"
                         @change="() => onFilter(c)">
                <el-option v-for="o in filterOptions(c)" :key="o.value" :label="o.label" :value="o.value" />
              </el-select>
            </el-form-item>
            <el-form-item>
              <el-button v-if="!st(c).started" type="primary" size="small" :loading="st(c).loading"
                         :disabled="c.filter && !st(c).filter" @click="treeStart(c)">开始扫描</el-button>
              <template v-else>
                <el-button size="small" :disabled="!st(c).treePath" @click="treeUp(c)">上一级</el-button>
                <el-button size="small" :loading="st(c).loading"
                           :disabled="treeInfo(c).state === 'running'" @click="treeRescan(c)">重新扫描</el-button>
                <el-button v-if="c.cancel_op && isTreeBusy(c)" size="small" :loading="st(c).cancelling"
                           @click="cancelTree(c)">取消</el-button>
              </template>
              <el-tag size="small" :type="treeStateType(c)">{{ treeStateText(c) }}</el-tag>
              <span v-if="st(c).started" class="plg-hint plg-tree-path">{{ st(c).treePath || treeRoot(c) || '/' }}</span>
            </el-form-item>
          </el-form>
          <div class="plg-table-wrap">
          <el-table :data="treeRows(c)" size="small" class="plg-table"
                    :row-class-name="({ row }) => (row.t === 'd' ? 'plg-tree-dir' : 'plg-tree-file')"
                    @row-click="(row) => treeEnter(c, row)">
            <el-table-column v-for="col in columnsOf(c)" :key="col.key" :prop="col.key" :label="col.label"
                             :width="col.width" :min-width="col.min_width || 120"
                             :align="col.format === 'bytes' || col.format === 'kbytes' ? 'right' : 'left'"
                             show-overflow-tooltip>
              <template #default="{ row }">
                <span v-if="col.key === 'p'" :class="{ mono: true }">{{ row.__name }}</span>
                <el-tag v-else-if="col.key === 't'" size="small" effect="plain"
                        :type="row.t === 'd' ? 'primary' : 'info'">{{ row.t === 'd' ? '目录' : '文件' }}</el-tag>
                <span v-else :class="{ mono: col.format === 'mono' }">{{ fmt(row[col.key], col.format, col) }}</span>
              </template>
            </el-table-column>
            <template #empty>
              <el-empty :description="treeEmptyText(c)" :image-size="46" />
            </template>
          </el-table>
          </div>
          <div v-if="st(c).started" class="plg-hint plg-table-hint">
            共 {{ treeInfo(c).entries }} 项 · {{ fmt(treeInfo(c).bytes, 'bytes') }}
            <template v-if="treeInfo(c).state === 'running'">· 扫描中，列表会继续刷新</template>
            <template v-else-if="treeInfo(c).truncated">· 结果已截断</template>
          </div>
          <div v-if="treeAllRows(c).length > pageSize(c)" class="plg-pager">
            <el-pagination :layout="isPhone ? 'prev, pager, next' : 'total, prev, pager, next'"
                           :pager-count="isPhone ? 3 : 7" :small="isPhone"
                           :total="treeAllRows(c).length" :page-size="pageSize(c)" :current-page="st(c).page"
                           @current-change="(p) => onPage(c, p)" />
          </div>
        </template>


        <!-- 文件管理：直接用设备详情「文件」页签的 FileManagerCard，禁止插件另写文件界面 -->
        <template v-else-if="c.type === 'fs'">
          <FileManagerCard embedded :devid="devid" :sys="fsSys" :sys-empty="fsEmpty" :can-edit="fsCanEdit"
                           :editor-url="fsEditorUrl" :ws-url="fsWsUrl"
                           :path="st(c).fsPath || ''" @path="(p) => (st(c).fsPath = p)" />
        </template>

        <template v-else-if="c.type === 'form' && c.display === 'drawer'">
          <el-row align="middle" class="plg-drawer-entry">
            <el-text type="info" size="small">{{ selText(c.sub || '') }}</el-text>
            <span class="spacer" />
            <el-text v-if="!opAllowed(c, { op: c.submit, write: c.write })" type="info" size="small">
              {{ isLocal ? '本地页只读' : '需要写权限' }}
            </el-text>
            <el-button type="primary" size="small"
                       :disabled="!available || !opAllowed(c, { op: c.submit, write: c.write }) || (c.disabled_without_sel && !selection.row)"
                       @click="openFormDrawer(c)">{{ selText(c.trigger || c.title || '修改') }}</el-button>
          </el-row>
        </template>

        <template v-else-if="c.type === 'form'">
          <el-form :ref="(el) => setFormRef(c, el)" :model="st(c).form" :rules="rulesOf(c)"
                   label-width="96px" :label-position="isPhone ? 'top' : 'right'" class="plg-form"
                   :class="{ 'plg-form-2col': cardSpan(c) === 2 && visibleFields(c).length >= 3 }" @submit.prevent>
            <el-form-item v-for="f in visibleFields(c)" :key="f.key" :label="f.label" :prop="f.key">
              <div class="plg-field-row">
                <el-radio-group v-if="f.type === 'radio'" v-model="st(c).form[f.key]">
                  <el-radio-button v-for="o in optionsOf(c, f)" :key="o.value" :value="o.value">
                    {{ o.label }}
                  </el-radio-button>
                </el-radio-group>
                <el-select v-else-if="f.type === 'multi_select'" v-model="st(c).form[f.key]"
                           multiple collapse-tags collapse-tags-tooltip class="plg-field"
                           :placeholder="f.placeholder || '可多选'">
                  <el-option v-for="o in optionsOf(c, f)" :key="o.value" :label="o.label" :value="o.value" />
                </el-select>
                <el-select v-else-if="f.type === 'select'" v-model="st(c).form[f.key]"
                           :placeholder="f.placeholder || '请选择'" filterable clearable
                           :allow-create="f.allow_create === true" default-first-option class="plg-field">
                  <el-option v-for="o in optionsOf(c, f)" :key="o.value" :label="o.label" :value="o.value" />
                </el-select>
                <el-switch v-else-if="f.type === 'switch'" v-model="st(c).form[f.key]" />
                <el-input-number v-else-if="f.type === 'number'" v-model="st(c).form[f.key]"
                                 :min="f.min" :max="f.max" controls-position="right" class="plg-num" />
                <el-input v-else-if="f.type === 'textarea'" v-model="st(c).form[f.key]" type="textarea"
                          :rows="f.rows || 3" :placeholder="f.placeholder || ''" class="plg-field" />
                <el-input v-else v-model="st(c).form[f.key]" :placeholder="f.placeholder || '请输入'"
                          :type="f.type === 'password' ? 'password' : 'text'" clearable class="plg-field" />
                <!-- ✦ 贴在字段右侧：字段级建议只回填这一个字段，其余输入保持原样 -->
                <AiAssist v-if="aiFormOf(c, f)" mode="field" :form-key="aiFormOf(c, f)" :devid="devid"
                          :fields="aiFieldsOf(c)" :values="st(c).form" :context="aiContext(c)"
                          :focus="aiFocusOf(f)" @apply="applyAi(c, $event)" />
              </div>
              <div v-if="f.hint" class="plg-hint">{{ f.hint }}</div>
            </el-form-item>
            <div class="plg-form-acts">
              <AiAssist v-if="c.ai_form" mode="form" :form-key="c.ai_form" :devid="devid"
                        :fields="aiFieldsOf(c)" :values="st(c).form" :context="aiContext(c)"
                        @apply="applyAi(c, $event)" />
              <el-button type="primary" :loading="st(c).saving"
                         :disabled="!opAllowed(c, { op: c.submit, write: c.write }) || !available"
                         @click="submitForm(c)">{{ c.submit_text || '提交' }}</el-button>
              <span v-if="c.submit_hint" class="plg-hint">{{ c.submit_hint }}</span>
              <span v-if="!opAllowed(c, { op: c.submit, write: c.write })" class="plg-hint">
                {{ isLocal ? '本地页只读，写操作请在管理台执行' : '需要「管理插件」权限' }}
              </span>
            </div>
          </el-form>
          <!-- 提交类表单直接把结果放在卡片里（诊断、ping、日志），不用再单独放一张文本卡片 -->
          <div v-if="c.show_result && st(c).result" class="plg-result">
            <div class="plg-result-h">
              <span class="plg-sub">{{ c.result_title || '输出' }}</span>
              <el-tag v-for="m in c.result_meta || []" :key="m.key" size="small" effect="plain">
                {{ m.label }}{{ fmt(vget(st(c).result, m.key), m.format) }}
              </el-tag>
              <span class="spacer" />
              <!-- 作业式长任务（nmap 扫描）：能开始就得能停，等超时不是停止 -->
              <el-button v-if="c.cancel_op && resultBusy(c)" size="small" :loading="st(c).cancelling"
                         @click="cancelResult(c)">停止</el-button>
              <el-tag v-if="c.result_refresh_ms && st(c).resultPaused" size="small" type="info" effect="plain">已暂停</el-tag>
              <el-button v-if="c.result_refresh_ms" link size="small" @click="toggleResultPause(c)">
                {{ st(c).resultPaused ? '继续跟随' : '暂停跟随' }}
              </el-button>
              <el-button link type="primary" size="small" @click="copyText(resultText(c))">复制</el-button>
            </div>
            <!-- 结构化结果（扫描到的主机、端口）：能排序、能展开、能直接接入，
                 比把 JSON 塞进 pre 有用；非结构化输出仍走下面的 pre -->
            <template v-if="c.result_table">
              <div v-if="c.result_table.note" class="plg-hint">{{ c.result_table.note }}</div>
              <el-table :data="resultRows(c)" size="small" class="plg-table plg-result-table"
                        row-key="host" :empty-text="c.result_table.empty || '没有结果'">
                <el-table-column v-if="c.result_table.expand" type="expand">
                  <template #default="{ row }">
                    <div class="plg-sub-table">
                      <el-table v-if="(row[c.result_table.expand.path] || []).length"
                                :data="row[c.result_table.expand.path]" size="small">
                        <el-table-column v-for="col in c.result_table.expand.columns" :key="col.key"
                                         :prop="col.key" :label="col.label" :width="col.width"
                                         :min-width="col.min_width || 100"
                                         show-overflow-tooltip>
                          <template #default="{ row: sr }">
                            <span :class="{ mono: col.format === 'mono' }">{{ fmt(sr[col.key], col.format, col) }}</span>
                          </template>
                        </el-table-column>
                      </el-table>
                      <div v-else class="plg-hint">{{ c.result_table.expand.empty || '没有详情' }}</div>
                    </div>
                  </template>
                </el-table-column>
                <el-table-column v-for="col in c.result_table.columns" :key="col.key"
                                 :prop="col.key" :label="col.label" :width="col.width"
                                 :min-width="col.min_width || 120"
                                 :sortable="col.sortable === false ? false : 'custom'"
                                 :sort-method="col.sortable === false || !col.numeric
                                   ? undefined : (a, b) => (Number(a[col.key]) || 0) - (Number(b[col.key]) || 0)"
                                 show-overflow-tooltip>
                  <template #default="{ row }">
                    <el-tag v-if="col.format === 'tag'" size="small" effect="plain"
                            :type="tagType(row[col.key])">{{ fmt(row[col.key], col.format, col) }}</el-tag>
                    <span v-else :class="{ mono: col.format === 'mono' }">{{ fmt(row[col.key], col.format, col) }}</span>
                  </template>
                </el-table-column>
                <!-- 与 relay 的部署库比对：扫到的主机是「已登记」还是「新主机」。
                     设备插件读不到 relay 数据，这条标注只能在管理台做。 -->
                <el-table-column v-if="c.result_table.known && knownHosts" label="状态" width="86" align="center">
                  <template #default="{ row }">
                    <el-tag v-if="isKnown(c, row)" size="small" type="info" effect="plain">已登记</el-tag>
                    <el-tag v-else size="small" type="success" effect="plain">新主机</el-tag>
                  </template>
                </el-table-column>
                <el-table-column v-if="resultActions(c).length" label="操作" width="90" align="right">
                  <template #default="{ row }">
                    <el-button v-for="a in resultActions(c, row)" :key="a.label" link size="small" type="primary"
                               @click="runClientAction(c, a, row)">{{ a.label }}</el-button>
                  </template>
                </el-table-column>
              </el-table>
              <div v-if="resultAllRows(c).length > pageSize(c)" class="plg-pager">
                <el-pagination :layout="isPhone ? 'prev, pager, next' : 'total, prev, pager, next'"
                               :pager-count="isPhone ? 3 : 7" :small="isPhone"
                               :total="resultAllRows(c).length" :page-size="pageSize(c)" :current-page="st(c).page"
                               @current-change="(p) => onPage(c, p)" />
              </div>
              <div v-if="c.result_table.more_key && st(c).result[c.result_table.more_key]" class="plg-hint">
                还有 {{ st(c).result[c.result_table.more_key] }} 条未显示，缩小范围再扫
              </div>
            </template>
            <pre v-else-if="resultText(c)" class="plg-pre">{{ resultText(c) }}</pre>
            <el-empty v-else description="没有输出" :image-size="40" />
          </div>
        </template>

        <template v-else-if="c.type === 'console'">
          <div v-if="!consoleReady(c)" class="plg-hint plg-console-empty">
            {{ c.empty || '请先在左侧列表中选择一项' }}
          </div>
          <template v-else>
            <el-form v-if="(c.fields || []).length" inline size="small" class="plg-console-bar" @submit.prevent>
              <el-form-item v-for="f in visibleFields(c)" :key="f.key" :label="f.label">
                <el-select v-if="f.type === 'select'" v-model="st(c).form[f.key]" size="small" class="plg-console-field"
                           :placeholder="f.placeholder || '选择'">
                  <el-option v-for="o in optionsOf(c, f)" :key="o.value" :label="o.label" :value="o.value" />
                </el-select>
                <el-input-number v-else-if="f.type === 'number'" v-model="st(c).form[f.key]" size="small"
                                 :min="f.min" :max="f.max" controls-position="right" class="plg-console-num" />
                <el-switch v-else-if="f.type === 'switch'" v-model="st(c).form[f.key]" />
                <el-input v-else v-model="st(c).form[f.key]" size="small" clearable class="plg-console-field"
                          :placeholder="f.placeholder || ''" />
              </el-form-item>
              <el-form-item v-if="c.submit || c.ai_form">
                <el-button v-if="c.submit" type="primary" size="small" :loading="st(c).console.running"
                           :disabled="!opAllowed(c, { op: c.submit, write: c.write }) || !available"
                           @click="runConsole(c, null, true)">{{ c.submit_text || '执行' }}</el-button>
                <AiAssist v-if="c.ai_form" mode="form" :form-key="c.ai_form" :devid="devid"
                          :fields="aiFieldsOf(c)" :values="st(c).form" :context="aiContext(c)"
                          @apply="applyAi(c, $event)" />
              </el-form-item>
            </el-form>
            <el-space v-if="(c.presets || []).length" wrap class="plg-console-presets">
              <el-tag v-if="c.presets_label" size="small" type="info" effect="plain" class="plg-presets-label">{{ c.presets_label }}</el-tag>
              <el-button v-for="pr in c.presets" :key="pr.label" size="small" plain
                         :disabled="!opAllowed(c, { op: c.submit, write: c.write }) || !available"
                         @click="runConsole(c, pr, false)">{{ pr.label }}</el-button>
            </el-space>
            <el-row align="middle" class="plg-console-head">
              <span class="plg-sub">{{ c.result_title || '输出' }}</span>
              <el-tag v-for="m in c.result_meta || []" :key="m.key" size="small" effect="plain">
                {{ m.label }}{{ consoleMetaVal(c, m) }}
              </el-tag>
              <span v-if="consoleAt(c)" class="plg-hint">{{ clock(consoleAt(c)) }}</span>
              <span class="spacer" />
              <el-tag v-if="c.load && c.refresh_ms && st(c).console.paused" size="small" type="info" effect="plain">已暂停</el-tag>
              <el-button v-if="c.load && c.refresh_ms" link size="small" @click="toggleConsolePause(c)">
                {{ st(c).console.paused ? '继续跟随' : '暂停跟随' }}
              </el-button>
              <el-button link size="small" :loading="st(c).loading || st(c).console.running" @click="consoleRefresh(c)">刷新</el-button>
              <el-button link size="small" @click="consoleClear(c)">清空</el-button>
              <el-button link type="primary" size="small" :disabled="!consoleOutput(c)"
                         @click="copyText(consoleOutput(c))">复制</el-button>
            </el-row>
            <pre v-if="consoleOutput(c)" class="plg-pre plg-console-out">{{ consoleOutput(c) }}</pre>
            <el-empty v-else-if="!st(c).loading && !st(c).console.running && !consoleErr(c)"
                      :description="c.empty || '没有输出'" :image-size="40" />
          </template>
        </template>

        <template v-else-if="c.type === 'stream'">
          <!-- 流式通道：串口控制台这类需要持续收发的场景，不再靠轮询或单次取 N 行 -->
          <el-form inline size="small" class="plg-console-bar plg-stream-bar" @submit.prevent>
            <el-form-item v-for="f in c.fields || []" :key="f.key" :label="f.label">
              <el-select v-if="f.type === 'select'" v-model="st(c).form[f.key]" size="small" class="plg-stream-sel">
                <el-option v-for="o in optionsOf(c, f)" :key="o.value" :label="o.label" :value="o.value" />
              </el-select>
              <el-input-number v-else-if="f.type === 'number'" v-model="st(c).form[f.key]" size="small"
                               :min="f.min" :max="f.max" controls-position="right" class="plg-stream-num" />
              <el-switch v-else-if="f.type === 'switch'" v-model="st(c).form[f.key]" />
            </el-form-item>
            <el-form-item>
              <el-button size="small" :type="st(c).stream.on ? 'danger' : 'primary'"
                         :loading="st(c).stream.connecting" @click="toggleStream(c)">
                {{ st(c).stream.on ? '断开' : '连接' }}
              </el-button>
              <el-tag size="small" effect="plain" :type="st(c).stream.on ? 'success' : 'info'">
                {{ st(c).stream.on ? '已连接' : '未连接' }}
              </el-tag>
            </el-form-item>
            <el-form-item>
              <!-- 收到的原始字节不丢：文本模式按 UTF-8 显示，HEX 模式按字节显示 -->
              <el-button link size="small" @click="st(c).stream.hex = !st(c).stream.hex">
                {{ st(c).stream.hex ? '文本' : 'HEX' }}
              </el-button>
              <el-button link size="small" @click="clearStream(c)">清空</el-button>
              <el-button link size="small" @click="copyText(streamText(c))">复制</el-button>
            </el-form-item>
          </el-form>
          <el-alert v-if="st(c).stream.err" type="error" :closable="false" show-icon :title="st(c).stream.err" />
          <pre :ref="(el) => setStreamRef(c, el)" class="plg-pre plg-stream-out">{{ streamText(c) || c.empty || '未连接' }}</pre>
          <el-input v-if="c.allow_input !== false" v-model="st(c).stream.input" size="small"
                    class="plg-stream-in"
                    :placeholder="st(c).stream.ro ? '只读模式' : '输入内容，回车发送'"
                    :disabled="!st(c).stream.on || st(c).stream.ro" @keyup.enter="sendStream(c)">
            <template #append>
              <el-button :disabled="!st(c).stream.on || st(c).stream.ro" @click="sendStream(c)">发送</el-button>
            </template>
          </el-input>
        </template>

        <template v-else-if="c.type === 'chart'">
          <el-form inline size="small" class="plg-console-bar plg-chart-bar" @submit.prevent>
            <el-form-item label="指标">
              <el-select v-model="chartSt(c).selected" multiple filterable
                         placeholder="选择指标" class="series-select plg-chart-select"
                         :disabled="!available" @change="() => onChartPick(c)">
                <template #header>
                  <div class="plg-hint">已选 {{ chartSt(c).selected.length }} / {{ chartEnabled(c).length }}</div>
                </template>
                <el-option v-for="it in chartEnabled(c)" :key="it.series"
                           :label="chartItemLabel(c, it.series)" :value="it.series" />
              </el-select>
            </el-form-item>
            <el-form-item>
              <el-button size="small" :disabled="!available" @click="onChartAll(c)">全选</el-button>
              <el-button size="small" :disabled="!available" @click="onChartClear(c)">清空</el-button>
              <el-button size="small" :loading="chartSt(c).loading" :disabled="!available"
                         @click="loadChartData(c, true)">全量</el-button>
            </el-form-item>
          </el-form>
          <div v-if="chartSt(c).err" class="plg-hint plg-chart-err">{{ chartSt(c).err }}</div>
          <div v-if="!chartEnabled(c).length && !chartSt(c).loading" class="plg-hint">
            该设备还没有启用的采样指标，可在「采样配置」中添加
          </div>
          <div v-else-if="c.readonly_local && isLocal" class="plg-hint series-tip">
            本地页只读：取消选择只隐藏曲线，采样配置请在管理台修改
          </div>
          <div v-else-if="chartSt(c).selected.length" class="plg-hint series-tip">
            采样启停请到「采样配置」操作；这里只选择要显示的曲线
          </div>
          <div v-for="g in chartActiveGroups(c)" :key="g.key" class="chart-box">
            <div class="chart-title">{{ g.title || g.key }}</div>
            <div v-if="!chartGroupHasPoints(c, g.key)" class="chart-empty">等待第一个采样点…</div>
            <canvas :ref="(el) => setChartCanvas(c, g.key, el)" />
          </div>
        </template>

        <template v-else-if="c.type === 'text'">
          <div v-if="c.meta && c.meta.length" class="plg-meta">
            <el-tag v-for="m in c.meta" :key="m.key" size="small" effect="plain">
              {{ m.label }}{{ fmt(vget(st(c).data, m.key), m.format) }}
            </el-tag>
            <span class="spacer" />
            <el-button link type="primary" size="small" @click="copyText(textOf(c))">复制</el-button>
          </div>
          <pre v-if="textOf(c) && !c.plain" class="plg-pre">{{ textOf(c) }}</pre>
          <div v-else-if="textOf(c) && c.plain" class="plg-text">{{ textOf(c) }}</div>
          <el-empty v-else-if="!st(c).loading"
                    :description="st(c).err ? '未能读取' : (c.empty || '没有输出')" :image-size="42" />
        </template>

        <template v-else-if="c.type === 'actions'">
          <div class="plg-actions">
            <el-button v-for="a in c.items || []" :key="a.label" :type="a.danger ? 'danger' : 'primary'"
                       :loading="st(c).saving" :disabled="!opAllowed(c, a) || !available"
                       @click="runAction(c, a, null)">
              {{ a.label }}
            </el-button>
          </div>
          <div v-if="c.hint" class="plg-hint plg-actions-hint">{{ c.hint }}</div>
          <div v-if="!canWriteCard(c) && (c.items || []).some((a) => a.write === true || writeOps.includes(a.op))"
               class="plg-hint plg-actions-hint">
            {{ isLocal ? '本地页只读，写操作请在管理台执行' : '需要「管理插件」权限' }}
          </div>
        </template>

        <div v-else-if="c.type !== 'html'" class="plg-hint">未知卡片类型：{{ c.type }}</div>

        <!-- 动作回执：toast 只负责瞬时提示，这里留下「做了什么、成没成、能不能重试」；
             抽屉表单失败时回执显示在抽屉里（卡片被遮住），只保留一份避免重复播报 -->
        <el-alert v-if="st(c).receipt && !(c.type === 'form' && c.display === 'drawer' && formDlg.open && formDlg.card === c)"
                  class="plg-receipt" :class="st(c).receipt.ok ? 'is-ok' : 'is-err'"
                  :type="st(c).receipt.ok ? 'success' : 'error'" :closable="false" show-icon
                  :title="st(c).receipt.text">
          <template #default>
            <span class="plg-receipt-time">{{ clock(st(c).receipt.at) }}</span>
            <span class="spacer" />
            <el-button v-if="st(c).receipt.retry" link type="primary" size="small" @click="retryReceipt(c)">重试</el-button>
            <el-button link size="small" @click="st(c).receipt = null">关闭</el-button>
          </template>
        </el-alert>
      </div>
      </el-collapse-transition>
    </el-card>
    </template>

    <!-- 危险配置回滚条：提交成功后在倒计时内「保留 / 回滚」，固定可见（el-affix + el-alert） -->
    <el-affix v-if="activeRollback" position="bottom" :offset="18" class="plg-rollbar-affix">
      <el-alert class="plg-rollbar" type="warning" :closable="false" show-icon>
        <template #default>
          <span class="plg-rollbar-row">
            <span class="plg-rollbar-txt">
              配置已应用<template v-if="activeRollback.r.target">（{{ activeRollback.r.target }}）</template>，
              <b>{{ activeRollback.r.remaining }}s</b> 后自动回滚
            </span>
            <span class="spacer" />
            <el-button size="small" type="primary" @click="doRollbackOp(activeRollback.c, 'keep')">
              {{ activeRollback.r.cfg.keep_text || '保留配置' }}
            </el-button>
            <el-button size="small" type="danger" plain @click="doRollbackOp(activeRollback.c, 'rollback')">
              {{ activeRollback.r.cfg.rollback_text || '立即回滚' }}
            </el-button>
          </span>
        </template>
      </el-alert>
    </el-affix>

    <!-- 行详情抽屉：row_detail 声明字段与 detail_op，点行/详情打开 -->
    <el-drawer v-model="detailDlg.open" :title="detailDlg.title" :size="isPhone ? '100%' : '460px'"
               append-to-body class="plg-detail-drawer">
      <div v-loading="detailDlg.loading" class="plg-detail-body">
        <el-alert v-if="detailDlg.err" type="error" :closable="false" show-icon :title="detailDlg.err" />
        <el-descriptions v-else-if="detailDlg.data" :column="1" border size="small" label-width="110px" class="plg-kv">
          <el-descriptions-item v-for="f in detailFieldList()" :key="f.key" :label="f.label">
            <span :class="{ mono: f.format === 'mono' }">{{ detailValue(f) }}</span>
          </el-descriptions-item>
        </el-descriptions>
        <el-empty v-else-if="!detailDlg.loading" description="没有详情" :image-size="46" />
      </div>
    </el-drawer>

    <!-- 抽屉表单：修改类配置点入口才展开，按当前值/选中行预填 -->
    <el-drawer v-model="formDlg.open" :title="formDlg.title" :size="isPhone ? '100%' : '460px'"
               append-to-body class="plg-form-drawer">
      <template v-if="formDlg.card">
        <el-form :ref="(el) => setFormRef(formDlg.card, el)" :model="st(formDlg.card).form"
                 :rules="rulesOf(formDlg.card)" label-width="96px" :label-position="isPhone ? 'top' : 'right'" class="plg-form" @submit.prevent>
          <el-form-item v-for="f in visibleFields(formDlg.card)" :key="f.key" :label="f.label" :prop="f.key">
            <div class="plg-field-row">
              <el-radio-group v-if="f.type === 'radio'" v-model="st(formDlg.card).form[f.key]">
                <el-radio-button v-for="o in optionsOf(formDlg.card, f)" :key="o.value" :value="o.value">{{ o.label }}</el-radio-button>
              </el-radio-group>
              <el-select v-else-if="f.type === 'multi_select'" v-model="st(formDlg.card).form[f.key]"
                         multiple collapse-tags collapse-tags-tooltip class="plg-field" :placeholder="f.placeholder || '可多选'">
                <el-option v-for="o in optionsOf(formDlg.card, f)" :key="o.value" :label="o.label" :value="o.value" />
              </el-select>
              <el-select v-else-if="f.type === 'select'" v-model="st(formDlg.card).form[f.key]"
                         :placeholder="f.placeholder || '请选择'" filterable clearable
                         :allow-create="f.allow_create === true" default-first-option class="plg-field">
                <el-option v-for="o in optionsOf(formDlg.card, f)" :key="o.value" :label="o.label" :value="o.value" />
              </el-select>
              <el-switch v-else-if="f.type === 'switch'" v-model="st(formDlg.card).form[f.key]" />
              <el-input-number v-else-if="f.type === 'number'" v-model="st(formDlg.card).form[f.key]"
                               :min="f.min" :max="f.max" controls-position="right" class="plg-num" />
              <el-input v-else-if="f.type === 'textarea'" v-model="st(formDlg.card).form[f.key]" type="textarea"
                        :rows="f.rows || 3" :placeholder="f.placeholder || ''" class="plg-field" />
              <el-input v-else v-model="st(formDlg.card).form[f.key]" :placeholder="f.placeholder || '请输入'"
                        clearable class="plg-field" />
              <AiAssist v-if="aiFormOf(formDlg.card, f)" mode="field" :form-key="aiFormOf(formDlg.card, f)"
                        :devid="devid" :fields="aiFieldsOf(formDlg.card)" :values="st(formDlg.card).form"
                        :context="aiContext(formDlg.card)" :focus="aiFocusOf(f)" @apply="applyAi(formDlg.card, $event)" />
            </div>
            <div v-if="f.hint" class="plg-hint">{{ f.hint }}</div>
          </el-form-item>
        </el-form>
        <div v-if="formDlg.card.show_result && st(formDlg.card).result" class="plg-result plg-drawer-result">
          <div class="plg-result-h">
            <span class="plg-sub">{{ formDlg.card.result_title || '结果' }}</span>
            <span class="spacer" />
            <el-button link type="primary" size="small" @click="copyText(resultText(formDlg.card))">复制</el-button>
          </div>
          <pre class="plg-pre">{{ resultText(formDlg.card) }}</pre>
        </div>
        <el-alert v-if="st(formDlg.card).receipt" class="plg-receipt plg-drawer-receipt"
                  :class="st(formDlg.card).receipt.ok ? 'is-ok' : 'is-err'"
                  :type="st(formDlg.card).receipt.ok ? 'success' : 'error'" :closable="false" show-icon
                  :title="st(formDlg.card).receipt.text">
          <template #default>
            <span class="spacer" />
            <el-button v-if="st(formDlg.card).receipt.retry" link type="primary" size="small"
                       @click="retryReceipt(formDlg.card)">重试</el-button>
            <el-button link size="small" @click="st(formDlg.card).receipt = null">关闭</el-button>
          </template>
        </el-alert>
        <div class="plg-drawer-acts">
          <AiAssist v-if="formDlg.card.ai_form" mode="form" :form-key="formDlg.card.ai_form" :devid="devid"
                    :fields="aiFieldsOf(formDlg.card)" :values="st(formDlg.card).form"
                    :context="aiContext(formDlg.card)" @apply="applyAi(formDlg.card, $event)" />
          <span v-if="formDlg.card.confirm" class="plg-hint">{{ selText(formDlg.card.confirm) }}</span>
          <span class="spacer" />
          <el-button @click="formDlg.open = false">取消</el-button>
          <el-button type="primary" :loading="st(formDlg.card).saving"
                     :disabled="!opAllowed(formDlg.card, { op: formDlg.card.submit, write: formDlg.card.write })"
                     @click="submitForm(formDlg.card)">{{ formDlg.card.submit_text || '保存' }}</el-button>
        </div>
      </template>
    </el-drawer>

    <!-- 通用行编辑：schema 用 row_edit 声明字段与保存 op，弹窗由 el-form 按字段渲染 -->
    <el-dialog v-model="rowEditDlg.open" :title="rowEditDlg.title" width="440px" append-to-body class="plg-row-edit-dlg">
      <el-form ref="rowEditFormRef" :model="rowEditDlg.model" :rules="rowEditRules" label-width="104px"
               @submit.prevent>
        <el-form-item v-for="f in rowEditDlg.fields" :key="f.key" :label="f.label" :prop="f.key">
          <el-input-number v-if="f.type === 'number'" v-model="rowEditDlg.model[f.key]"
                           :min="f.min" :max="f.max" controls-position="right" class="plg-num" />
          <el-switch v-else-if="f.type === 'switch'" v-model="rowEditDlg.model[f.key]" />
          <el-input v-else v-model="rowEditDlg.model[f.key]" :placeholder="f.placeholder || ''" clearable />
          <div v-if="f.hint" class="plg-hint">{{ f.hint }}</div>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="rowEditDlg.open = false">取消</el-button>
        <el-button type="primary" :loading="rowEditDlg.saving" @click="submitRowEdit">保存</el-button>
      </template>
    </el-dialog>

    <!-- 设备条目的名称/备注：存管理端，不写设备；只在管理台、且有 meta 权限时出现 -->
    <el-dialog v-model="metaDlg.open" title="名称与备注" width="420px" append-to-body class="plg-meta-dlg">
      <el-form label-width="56px" @submit.prevent>
        <el-form-item label="对象"><span class="mono">{{ metaDlg.scope }} / {{ metaDlg.key }}</span></el-form-item>
        <el-form-item label="名称">
          <el-input v-model="metaDlg.name" maxlength="40" show-word-limit placeholder="例如 主串口、车间网关" />
        </el-form-item>
        <el-form-item label="备注">
          <el-input v-model="metaDlg.note" type="textarea" :rows="2" maxlength="400" show-word-limit
                    placeholder="给现场同事看的说明，可留空" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="metaDlg.open = false">取消</el-button>
        <el-button type="primary" :loading="metaDlg.saving" @click="saveMeta">保存</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { computed, defineAsyncComponent, nextTick, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { pluginBus, closePluginBus } from '@/shared/plugin-bus.js'
import AiAssist from '@/components/AiAssist.vue'
import MarkdownView from '@/components/MarkdownView.vue'
const FileManagerCard = defineAsyncComponent(() => import('@/components/FileManagerCard.vue'))
import { noteAssistSubmit, rememberAssist } from '@/shared/ai-assist.js'
import { can } from '@/shared/store.js'
import { agoText, bytes as fmtBytes, copyText, cssColor, hexDump } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { pullSeriesPoints, pushSeriesPoint, seriesPoints } from '@/shared/metrics.js'
import { buildChartData, formatChartLabels, lineChartOptions } from '@/shared/chart-data.js'
import { mountToFsPath } from '@/shared/fs-path.js'
import { withLocalToken } from '@/shared/web-token.js'

const emit = defineEmits(['client-action', 'loaded'])

const props = defineProps({
  cards: { type: Array, default: () => [] },
  // fs 卡片复用设备详情「文件」页签：设备能力、编辑权限、本地页 WS/编辑器地址由外层透传
  fsSys: { type: Object, default: null },
  fsEmpty: { type: String, default: '' },
  fsCanEdit: { type: Boolean, default: false },
  fsWsUrl: { type: String, default: '' },
  fsEditorUrl: { type: String, default: '' },
  devid: { type: String, required: true },
  pluginId: { type: String, default: 'sysop' },
  isLocal: { type: Boolean, default: false },
  // 插件声明的写 op：这些调用走 plugin_call_write，由 relay 校验对应权限
  writeOps: { type: Array, default: () => [] },
  // op -> 权限点（缺省 device.plugin.write）；组件按 op 逐项判断按钮是否可用
  opPerms: { type: Object, default: () => ({}) },
  canWrite: { type: Boolean, default: true },
  // 插件停用时不去调用 op（否则按钮点了只会报「未加载」），只渲染静态结构；
  // 按需加载下 enabled 但未加载是正常态，调用会自动把插件拉起来
  available: { type: Boolean, default: true },
  // 传输层注入：{ call(pluginId, op, params, write) => Promise<envelope>, writePerm? }。
  // client 本地控制台等非管理台宿主传入自己的调用实现，不依赖管理台 WS/HTTP。
  transport: { type: Object, default: null },
})
// 卡片分区：top/bar 全宽，side 在右列，其余为 main。默认全部 main（兼容旧 schema）。
const hasSideCards = computed(() => (props.cards || []).some((c) => c.region === 'side'))
const orderedCards = computed(() => {
  const rank = (c) => (c.region === 'bar' ? 0 : c.region === 'top' ? 1 : c.region === 'side' ? 3 : 2)
  return (props.cards || []).slice().sort((a, b) => rank(a) - rank(b))
})
const { isPhone } = useBreakpoint()
const state = reactive({})
// 页面选择态：列表（select:"single" / row_detail）选中一行后，同页其它卡片可
// 用 $sel.<field> 引用它（服务→日志、接口→地址/路由、进程→信号抽屉）。
const selection = reactive({ row: null, from: '', key: '', field: '' })
const formRefs = {}
const tableWraps = {}
const kbMenus = {}
const inflight = new Map()
// 卡片的自动刷新与日志跟随：定时器按卡片 id 存，卸载/切插件时统一清掉
const refreshTimers = new Map()
const resultTimers = new Map()
// 流的 WebSocket 不放进 reactive：代理过的实例调 send/close 容易丢 this
const streamSockets = new Map()
const streamRefs = {}
const chatMsgEls = {}
// 监控图：canvas 引用、chart.js 实例与加载序号（按卡片 id 分组管理）
const chartCanvas = {}
const chartInstances = new Map()
const chartSeqs = new Map()
let ChartCtor = null
let chartLoading = null

function st(c) {
  const key = cardKey(c)
  if (!state[key]) {
    state[key] = {
      data: null, err: '', loading: false, saving: false, form: {}, page: 1, sort: null,
      result: null, cols: null, filter: '', q: '', facets: {}, link: 'up', ts: 0,
      // 变体默认选中第一个（或插件声明的 default_variant），分段控件才会有高亮
      variant: (c.variants && c.variants.length)
        ? (c.default_variant || c.variants[0].key || '')
        : '',
      defaultsApplied: false, lastSpec: '', wd: null, sig: '',
      // 键盘：选中的行、表格是否有焦点、Shift+F10 的动作菜单
      kbIndex: 0, kbFocus: false, kbMenu: false,
      cancelling: false,
      // 动作回执：成功/失败都留在卡片里，失败可以原样重试
      receipt: null,
      // 日志跟随暂停：暂停时保留内容，恢复后立刻补一次
      resultPaused: false,
      stream: { on: false, connecting: false, ro: false, err: '', buf: '', hex: false, raw: [], rawLen: 0, input: '' },
      // 图表卡片：配置、选中指标与进程名缓存（点位统一放在 shared/metrics.js）
      chart: { cfg: null, selected: [], loading: false, err: '', loaded: false, procNames: {}, subSpec: '' },
      // 控制台卡片：输出文本、元信息与运行状态（load 模式或 submit 模式共用）
      console: { out: '', meta: null, err: '', running: false, at: 0, paused: false, touched: false },
      // deepseek-harness 会话工作台：最近会话、当前会话消息、输入与模型配置抽屉
      chat: {
        inited: false, currentId: '', title: '', cwd: '', workspace: '', turns: 0,
        messages: [], loadingSession: false, sending: false, input: '', sessionErr: '',
        cfgLoaded: false, cfgOpen: false, cfgSaving: false, cfgForm: {}, cfgCurrent: {},
        model: '', effort: '', mode: '', perm: '', sideOpen: false,
      },
      // 表单提交成功后的回滚倒计时（网络地址应用等危险配置）
      rollback: null,
      // 折叠卡片：附加表/次要配置默认收起，点标题栏按钮展开
      collapsed: c.default_collapsed === true,
      // 文件管理当前目录：path_from_sel 声明时由选中行（如挂载点）驱动
      fsPath: '',
      // 页签卡片当前页签：默认第一个，避免 el-tabs 进来时一个页签都不亮
      tab: ((c.tabs || [])[0] && ((c.tabs || [])[0].id || (c.tabs || [])[0].label)) || '',
    }
  }
  return state[key]
}
function cardKey(c) { return c.id || c.title || c.type || 'card' }
// 页签卡片把子卡片的事件转给外层（与顶层卡片行为一致）
function forwardLoaded(pid) { emit('loaded', pid) }
function forwardClientAction(a) { emit('client-action', a) }
function showErr(c) {
  const e = st(c).err
  if (!e) return false
  const i = props.cards.indexOf(c)
  return !props.cards.slice(0, i).some((x) => st(x).err === e)
}
// 插件编译时带的兼容标识要和设备上的 root 辅助程序一致。agent 换了 helper 之后，
// 设备上安装的旧插件会一直报这句，重装 agent 救不了它 —— 出路是把插件重新部署一次。
function errHint(e) {
  const s = String(e || '')
  if (!/辅助程序不兼容|与 root 辅助程序/.test(s)) return ''
  return '这个插件与设备上的 root 辅助程序不是同一次构建：到插件中心把该插件重新部署一次，' +
    '或删掉设备上安装的版本，改用随包版本。'
}

// 行内操作可以声明由另一个插件执行（a.plugin）：进程表的采样归 sysinfo-proc，
// 发信号的特权归 sysop-proc，跨插件调用避免两份实现。
// 按需加载：第一次有调用成功，说明插件已被拉起；通知外层刷新列表里的 loaded 状态
const loadedSeen = new Set()
function noteLoaded(pid, r) {
  if (!r || r.ok !== true || loadedSeen.has(pid)) return
  loadedSeen.add(pid)
  emit('loaded', pid)
}
function call(op, params, target, forceWrite) {
  if (props.transport?.writePerm && !props.available) {
    return Promise.resolve({ ok: false, error: '插件已停用' })
  }
  const pid = target || props.pluginId
  const write = forceWrite === true || (pid === props.pluginId && props.writeOps.includes(op))
  if (props.transport && typeof props.transport.call === 'function') {
    return Promise.resolve(props.transport.call(pid, op, params || {}, write)).then((r) => {
      noteLoaded(pid, r)
      return r
    })
  }
  // 管理台走插件数据通道：一条 WS 复用，不再为每次动作单独建 HTTP 连接。
  // 通道没连上（反向代理拦截 WS 等）时自动退回 HTTP，功能不因传输层缺失而消失。
  const b = busOf()
  if (b && b.isReady()) return Promise.resolve(b.call(pid, op, params, write)).then((r) => { noteLoaded(pid, r); return r })
  const sysop = write ? 'plugin_call_write' : 'plugin_call'
  // 插件调用的参数必须放在 params 里：agent 对 plugin_call 只取
  // params.params 传给插件，平铺在顶层会被静默丢弃（表现为表单/排序/分页全无效）。
  return Promise.resolve(Api.post('/api/v1/agents/' + encodeURIComponent(props.devid) + '/plugin',
    { op: sysop, params: { id: pid, op, params: params || {} } })).then((r) => { noteLoaded(pid, r); return r })
}
// 卡片级只读：卡片可声明 readonly_local，在本地页连写入口也不显示
function canWriteCard(c) {
  return props.canWrite && !(props.isLocal && c.readonly_local)
}
// 单条动作是否可执行：写 op 的管理台权限由插件声明的 perm 决定
function opAllowed(c, a) {
  if (props.transport?.writePerm && !props.available) return false
  if (!a) return true
  const isWrite = a.write === true || props.writeOps.includes(a.op)
  if (!isWrite) return true
  if (props.isLocal) return !c.readonly_local
  return can(props.transport?.writePerm || props.opPerms[a.op] || 'device.plugin.write')
}

// 设备本地页没有插件数据通道（agent 内嵌页只暴露 HTTP），仍走原来的拉取方式
function busOf() {
  return props.isLocal || props.transport ? null : pluginBus(props.devid)
}
function useBus() {
  return !!busOf()
}
function subKey(c) {
  return props.pluginId + '#' + cardKey(c)
}

// 卡片参数：params / load_params 都支持（插件 schema 用的是 load_params）。
// 分页表格额外带 page/page_size/sort/dir，由插件按全量排序后再切片。
// 变体：一张表可以声明多组数据源（TCP/UDP/UNIX 共用列结构），
// 用分段控件切换，只换 load_params/data_path/columns，不新增卡片。
function variantOf(c) {
  const list = c.variants || []
  if (!list.length) return null
  const key = st(c).variant || c.default_variant || list[0].key
  return list.find((x) => x.key === key) || list[0]
}
function variantOptions(c) {
  return (c.variants || []).map((v) => ({ label: v.label || v.key, value: v.key }))
}
function subOf(c) {
  const v = variantOf(c)
  return (v && v.sub) || c.sub || ''
}
function emptyOf(c) {
  const v = variantOf(c)
  return (v && v.empty) || c.empty || '暂无数据'
}
function onVariant(c) {
  const s = st(c)
  // 列集合是按数据算的（hide_empty_columns），换数据源必须重算；排序键也不再适用
  s.cols = null
  s.sort = null
  s.page = 1
  loadCard(c, null, true)
}

function cardParams(c, extra) {
  const s = st(c)
  const v = variantOf(c)
  const raw = Object.assign({}, c.params || {}, c.load_params || {}, (v && v.load_params) || {}, extra || {})
  // $sel.<field> 引用页面选中行；未选中时值为 undefined，发给插件前去掉
  const out = {}
  for (const k of Object.keys(raw)) {
    const rv = resolveVal(raw[k], null)
    if (rv !== undefined && rv !== null && rv !== '') out[k] = rv
    else if (raw[k] !== undefined && raw[k] !== null && raw[k] !== '' && typeof raw[k] !== 'string') out[k] = raw[k]
  }
  if (c.type === 'console' && c.fields && c.fields.length) {
    for (const f of c.fields) {
      const fv = s.form[f.key]
      if (fv !== undefined && fv !== null && fv !== '') out[f.key] = fv
    }
  }
  if (c.filter && s.filter !== '' && s.filter !== undefined && s.filter !== null) out[c.filter.key] = s.filter
  // 服务端搜索：本地只过滤当前页会给出错误的总数，交给插件按 q 过滤
  if (c.search && c.search.server) {
    const q = String(s.q || '').trim()
    if (q) out[c.search.key || 'q'] = q
  }
  if (c.type === 'tree' && s.treePath) out.path = s.treePath
  if ((c.type === 'table' || c.type === 'console') && c.server_page) {
    out.page = s.page
    out.page_size = pageSize(c)
    const sm = (v && v.sort_map) || c.sort_map
    if (s.sort && sm && sm[s.sort.prop]) {
      out.sort = sm[s.sort.prop]
      out.dir = s.sort.order === 'ascending' ? 1 : -1
    }
  }
  return out
}

function resolveVal(v, row, form) {
  if (typeof v !== 'string') return v
  if (v === '$devid') return props.devid
  if (v === '$isLocal') return props.isLocal
  if (v.startsWith('$row.')) return row ? row[v.slice(5)] : undefined
  if (v.startsWith('$sel.')) return selection.row ? selection.row[v.slice(5)] : undefined
  if (v.startsWith('$form.')) return form ? form[v.slice(6)] : undefined
  return v
}
function resolve(obj, row, form) {
  if (Array.isArray(obj)) return obj.map((x) => (x && typeof x === 'object' ? resolve(x, row, form) : resolveVal(x, row, form)))
  if (!obj || typeof obj !== 'object') return obj
  const out = {}
  for (const k of Object.keys(obj)) {
    const v = obj[k]
    out[k] = (v && typeof v === 'object') ? resolve(v, row, form) : resolveVal(v, row, form)
  }
  return out
}
// 确认文案里点名对象：$row.unit → 实际服务名，$form.ifname → 表单里选的接口，$sel.x → 选中行
function fillText(t, row, form) {
  if (typeof t !== 'string') return t
  return t.replace(/\$(row|form|sel)\.([A-Za-z0-9_]+)/g, (m, src, k) => {
    const srcObj = src === 'row' ? row : (src === 'form' ? form : selection.row)
    const v = srcObj ? srcObj[k] : undefined
    return v === undefined || v === null ? '' : String(v)
  })
}
function selText(t) {
  return fillText(t, null, null)
}
function cardUsesSel(c) {
  if (c.requires_sel || c.sel_filter || c.mount_from_sel) return true
  try {
    const s = JSON.stringify([c.params || {}, c.load_params || {}, c.variants || [], c.actions || [], c.fields || []])
    return s.includes('$sel.')
  } catch (e) { return false }
}
function selKeyOf(c, row) {
  if (!row || typeof row !== 'object') return ''
  let field = c.select_key
  if (!field) {
    if ('unit' in row) field = 'unit'
    else if ('pid' in row) field = 'pid'
    else if ('ifname' in row) field = 'ifname'
    else if ('address' in row) field = 'address'
    else if ('id' in row) field = 'id'
    else field = 'name'
  }
  return field + '=' + String(row[field])
}
function isSelectedRow(c, row) {
  return !!(selection.row && selection.key && selection.key === selKeyOf(c, row))
}

// ------------------------------------------------------------ deepseek-harness 会话工作台
// 卡片类型 harness_chat：左侧最近 100 个 dsh 根会话（sessions 订阅），中间消息流
// （session_get），底部输入框（run，带 session_id 即续聊）；模型配置收进卡片内抽屉，
// 复用 config_get/config_set 字段声明，不另写一套配置界面。
function chatOf(c) { return st(c).chat }
function chatAgent(c) { return (c.params && c.params.agent) || 'deepseek' }
function chatBrand(c) { return c.brand || chatAgent(c) }
function chatBrandTag(c) { return c.brand_tag || 'HARNESS' }
function chatProduct(c) { return c.product_name || c.brand || chatAgent(c) }
function chatWorkspaceLabel(c) { return c.workspace_label || chatAgent(c) }
function chatPlaceholder(c) {
  return c.placeholder || ('描述你想让 ' + chatProduct(c) + ' 做什么；Enter 发送，Shift + Enter 换行')
}
function chatThinking(c) { return c.thinking_text || (chatProduct(c) + ' 正在工作…') }
function chatEmptyTitle(c) {
  return chatOf(c).currentId ? '这个会话还没有可显示的消息' : (c.empty_title || '探索未至之境')
}
function chatEmptyLead(c) {
  const ch = chatOf(c)
  if (ch.currentId) return c.empty_lead_cont || '直接输入继续这个历史会话，或从左侧切换其它会话。'
  return c.empty_lead_new || ('在下方输入开始新的 ' + chatProduct(c) + ' 会话；左侧记录最近 100 个历史会话，点击即可切换继续工作。')
}
function chatSessions(c) {
  const d = st(c).data || {}
  return Array.isArray(d.items) ? d.items : []
}
function chatTotal(c) {
  return Number((st(c).data || {}).total) || chatSessions(c).length
}
function chatWriteAllowed(c, op) {
  if (!props.canWrite || !props.available) return false
  if (props.isLocal) return !c.readonly_local
  return can(props.transport?.writePerm || props.opPerms[op] || 'device.plugin.write')
}
function chatConfigWritable(c) { return chatWriteAllowed(c, c.config_set_op || 'config_set') }
function chatOptionsWithCurrent(list, cur) {
  const arr = (list || []).map((x) => ({ label: x.label, value: x.value }))
  if (cur && !arr.some((o) => o.value === cur)) arr.unshift({ label: cur, value: cur })
  return arr
}
function chatModelOptions(c) { return chatOptionsWithCurrent(c.models, chatOf(c).model) }
function syncChatSelectors(c) {
  const ch = chatOf(c)
  const cur = ch.cfgCurrent || {}
  const pick = (v) => (v && v !== '__default__' ? v : '')
  ch.model = pick(cur.model)
  ch.effort = pick(cur.reasoning_effort)
  ch.mode = pick(cur.mode)
  ch.perm = pick(cur.permission_mode)
}
async function loadChatConfig(c, keepSel) {
  const ch = chatOf(c)
  try {
    const r = await call(c.config_get_op || 'config_get', { agent: chatAgent(c) })
    if (!r || r.ok !== true) return
    const d = r.data || {}
    const cur = d.current || {}
    const item = (d.items || []).find((x) => x && x.agent === chatAgent(c)) || {}
    const form = {
      api_key: '',
      base_url: cur.base_url || '',
      model: cur.model || '__default__',
      reasoning_effort: cur.reasoning_effort || '__default__',
      mode: cur.mode || '__default__',
      permission_mode: cur.permission_mode || '__default__',
      clear_api_key: false,
      set_default: item.default === true,
    }
    for (const f of c.config_fields || []) {
      if (form[f.key] === undefined) form[f.key] = f.default !== undefined ? f.default : ''
    }
    ch.cfgForm = form
    ch.cfgCurrent = cur
    ch.cfgLoaded = true
  } catch (e) {
    // 配置读取失败不阻塞会话阅读；保存时后端会再返回具体原因
  }
  if (!keepSel) syncChatSelectors(c)
}
function initChat(c) {
  const ch = chatOf(c)
  if (!props.available || ch.inited) return
  ch.inited = true
  loadChatConfig(c)
}
function setChatMsgsEl(c, el) {
  const k = cardKey(c)
  if (el) chatMsgEls[k] = el
  else delete chatMsgEls[k]
}
function scrollChatBottom(c) {
  nextTick(() => {
    const el = chatMsgEls[cardKey(c)]
    if (el) el.scrollTop = el.scrollHeight
  })
}
function openChatSession(c, it) {
  const ch = chatOf(c)
  if (!it || !it.id) return
  ch.sideOpen = false
  if (ch.loadingSession) return
  ch.loadingSession = true
  ch.sessionErr = ''
  call(c.get_op || 'session_get', { agent: chatAgent(c), session_id: it.id }).then((r) => {
    if (!r || r.ok !== true) {
      ch.sessionErr = (r && r.error) || '读取会话失败'
      ElMessage.error(ch.sessionErr)
      return
    }
    const d = r.data || {}
    ch.currentId = d.session_id || it.id
    ch.title = d.title || it.title || '未命名会话'
    ch.cwd = d.cwd || it.cwd || ''
    ch.workspace = d.workspace || it.workspace || ''
    ch.turns = Number(d.turns !== undefined ? d.turns : it.turns) || 0
    ch.messages = (d.messages || []).map((m) => ({
      role: m && m.role === 'assistant' ? 'assistant' : 'user',
      text: String((m && m.text) || ''),
    }))
    syncChatSelectors(c)
    if (d.model) ch.model = d.model
    if (d.reasoning_effort) ch.effort = d.reasoning_effort
  }).catch((e) => {
    ch.sessionErr = e.message || String(e)
    ElMessage.error(ch.sessionErr)
  }).finally(() => {
    ch.loadingSession = false
    scrollChatBottom(c)
  })
}
function newChatSession(c) {
  const ch = chatOf(c)
  ch.sideOpen = false
  ch.currentId = ''
  ch.title = ''
  ch.cwd = ''
  ch.workspace = ''
  ch.turns = 0
  ch.messages = []
  ch.input = ''
  ch.sessionErr = ''
  syncChatSelectors(c)
}
function openChatConfig(c) {
  if (!chatConfigWritable(c)) return
  const ch = chatOf(c)
  ch.cfgOpen = true
  loadChatConfig(c, true)
}
async function saveChatConfig(c) {
  const ch = chatOf(c)
  if (!chatConfigWritable(c)) return
  const params = { agent: chatAgent(c) }
  for (const f of c.config_fields || []) {
    const v = ch.cfgForm[f.key]
    if (v === undefined) continue
    if (v === '' && f.send_empty !== true) continue
    params[f.key] = v
  }
  ch.cfgSaving = true
  try {
    const r = await call(c.config_set_op || 'config_set', params, null, true)
    if (!r || r.ok !== true) {
      const msg = (r && r.error) || '保存配置失败'
      ElMessage.error(msg)
      return
    }
    ElMessage.success('配置已保存')
    ch.cfgOpen = false
    await loadChatConfig(c, !!ch.currentId)
    for (const x of props.cards || []) {
      if (x !== c && x.load === (c.config_get_op || 'config_get')) reloadCard(x)
    }
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    ch.cfgSaving = false
  }
}
function chatSelValue(v) {
  const s = String(v || '').trim()
  return s === '__default__' ? '' : s
}
function workspaceOf(cwd) {
  const parts = String(cwd || '').split('/').filter(Boolean)
  return parts.length ? parts[parts.length - 1] : ''
}
function canSendChat(c) {
  const ch = chatOf(c)
  return !!String(ch.input || '').trim() && !ch.sending && !ch.loadingSession &&
    chatWriteAllowed(c, c.run_op || 'run')
}
function onChatKey(c, ev) {
  if (ev && ev.key === 'Enter' && !ev.shiftKey && !ev.isComposing) {
    ev.preventDefault()
    if (canSendChat(c)) sendChat(c)
  }
}
async function sendChat(c) {
  const ch = chatOf(c)
  const text = String(ch.input || '').trim()
  if (!text || ch.sending) return
  if (!chatWriteAllowed(c, c.run_op || 'run')) {
    ElMessage.warning('当前账号没有执行编程 Agent 的权限')
    return
  }
  const params = { agent: chatAgent(c), prompt: text }
  const model = chatSelValue(ch.model)
  const effort = chatSelValue(ch.effort)
  const mode = chatSelValue(ch.mode)
  const perm = chatSelValue(ch.perm)
  if (model) params.model = model
  if (effort) params.reasoning_effort = effort
  if (mode) params.mode = mode
  if (perm) params.permission_mode = perm
  if (ch.currentId) params.session_id = ch.currentId
  const msg = { role: 'user', text }
  ch.messages.push(msg)
  ch.input = ''
  ch.sending = true
  ch.sessionErr = ''
  scrollChatBottom(c)
  try {
    const r = await call(c.run_op || 'run', params, null, true)
    if (!r || r.ok !== true) {
      const err = (r && r.error) || '发送失败'
      ch.sessionErr = err
      const idx = ch.messages.lastIndexOf(msg)
      if (idx >= 0) ch.messages.splice(idx, 1)
      if (!ch.input) ch.input = text
      ElMessage.error(err)
      return
    }
    const d = r.data || {}
    if (d.session_id) ch.currentId = d.session_id
    if (d.session_title) ch.title = d.session_title
    if (d.session_cwd) {
      ch.cwd = d.session_cwd
      ch.workspace = workspaceOf(d.session_cwd)
    }
    if (d.session_turns !== undefined) ch.turns = Number(d.session_turns) || ch.turns + 1
    else ch.turns += 1
    const reply = String(d.reply || d.text || '')
    if (reply) ch.messages.push({ role: 'assistant', text: reply })
    if (c.load) loadCard(c, null, true)
  } catch (e) {
    const err = e.message || String(e)
    ch.sessionErr = err
    const idx = ch.messages.lastIndexOf(msg)
    if (idx >= 0) ch.messages.splice(idx, 1)
    if (!ch.input) ch.input = text
    ElMessage.error(err)
  } finally {
    ch.sending = false
    scrollChatBottom(c)
  }
}

// ------------------------------------------------------------ 页面选择 / 行详情 / 抽屉表单
const detailDlg = reactive({ open: false, title: '', loading: false, err: '', data: null, fields: [], row: null, card: null })
const formDlg = reactive({ open: false, card: null, title: '' })
const rollbackTimers = new Map()

// 列表行点击：选中联动其它卡片；row_detail 打开详情抽屉（也顺带选中该行）
function onRowClick(c, row, ev) {
  const t = ev && ev.target
  if (t && t.closest && t.closest('button, .el-button, .el-dropdown, input, textarea, .el-select')) return
  if (c.select || c.row_detail) onSelectRow(c, row, true)
  if (c.row_detail) openRowDetail(c, row)
}
function onSelectRow(c, row, byUser = false) {
  if (!row) return
  const key = selKeyOf(c, row)
  const same = selection.key === key && selection.from === cardKey(c)
  selection.row = row
  selection.from = cardKey(c)
  selection.key = key
  // 文件卡声明 path_from_sel 时，用户点击选中行（如挂载点）决定文件管理当前目录；
  // 挂载点是宿主路径，要按 fs_root 换算成虚拟路径。同一行再点也要生效，
  // 方便用户从子目录回到该挂载点。自动选中首行不改文件目录，避免一进页面就弹提示。
  if (byUser) {
    for (const x of props.cards || []) {
      if (x.type === 'fs' && x.path_from_sel) {
        const fld = typeof x.path_from_sel === 'string' ? x.path_from_sel : (x.path_from_sel.field || 'mount')
        const p = row[fld]
        if (p === undefined || p === null || p === '') continue
        const fsRoot = (props.fsSys && props.fsSys.caps && props.fsSys.caps.fs_root) || '/'
        const mapped = mountToFsPath(String(p), fsRoot)
        if (!mapped.ok) {
          ElMessage.warning(mapped.reason)
          continue
        }
        st(x).fsPath = mapped.path
      }
    }
  }
  if (same) return
  for (const x of props.cards || []) {
    if (x === c) continue
    if (x.type === 'tree' && x.mount_from_sel) {
      const fld = typeof x.mount_from_sel === 'string' ? x.mount_from_sel : (x.mount_from_sel.field || 'mount')
      const m = row[fld]
      if (m !== undefined && m !== null && m !== '') {
        st(x).filter = m
        if (x.type === 'tree') {
          st(x).treePath = ''
          if (st(x).started) loadCard(x, null, true)
        }
      }
      continue
    }
    if (!cardUsesSel(x)) continue
    if (x.type === 'console') st(x).console.cleared = false
    if (x.type === 'console' || x.load) loadCard(x, null, true)
    else if (x.type === 'form' && x.display === 'drawer') applySelDefaults(x)
  }
}
function openRowDetail(c, row) {
  const rd = c.row_detail || {}
  detailDlg.card = c
  detailDlg.row = row
  detailDlg.title = rd.title ? fillText(rd.title, row, st(c).form) : '详情'
  detailDlg.fields = rd.fields || []
  detailDlg.err = ''
  detailDlg.data = rd.op ? null : row
  detailDlg.open = true
  if (!rd.op) {
    detailDlg.loading = false
    return
  }
  detailDlg.loading = true
  const params = resolve(rd.params || {}, row, st(c).form)
  call(rd.op, params, rd.plugin, false).then((r) => {
    detailDlg.loading = false
    if (!r || r.ok !== true) {
      detailDlg.err = (r && r.error) || '读取详情失败'
      return
    }
    detailDlg.data = r.data || {}
  }).catch((e) => {
    detailDlg.loading = false
    detailDlg.err = e.message || String(e)
  })
}
function detailValue(f) {
  if (!detailDlg.data) return ''
  const v = vget(detailDlg.data, f.key)
  return fmt(v, f.format, f)
}
function detailFieldList() {
  if (detailDlg.fields && detailDlg.fields.length) return detailDlg.fields
  const d = detailDlg.data
  if (!d || typeof d !== 'object') return []
  return Object.keys(d).map((k) => ({ label: k, key: k, format: typeof d[k] === 'number' ? 'mono' : undefined }))
}

// 抽屉表单：修改类配置不常驻页面，点入口才展开；打开时按当前数据/选中行预填
function applySelDefaults(c) {
  const s = st(c)
  const map = c.default_from_sel
  if (!map || !selection.row) return
  for (const k of Object.keys(map)) {
    const v = vget(selection.row, map[k])
    if (v !== undefined && v !== null) s.form[k] = v
  }
  for (const f of c.fields || []) {
    if (f.from_sel && selection.row[f.from_sel] !== undefined) s.form[f.key] = selection.row[f.from_sel]
  }
}
function applyDrawerDefaults(c) {
  const s = st(c)
  initForm(c)
  if (c.default_from && s.data) {
    for (const k of Object.keys(c.default_from)) {
      const v = vget(s.data, c.default_from[k])
      if (v !== '' && v !== null && v !== undefined) s.form[k] = v
    }
  }
  if (c.default_from_sel) applySelDefaults(c)
}
function openFormDrawer(c) {
  if (c.disabled_without_sel && !selection.row) return
  applyDrawerDefaults(c)
  formDlg.card = c
  formDlg.title = c.drawer_title || c.title || '修改'
  formDlg.open = true
}
function drawerVisibleFields(c) {
  return visibleFields(c)
}

// ------------------------------------------------------------ 控制台卡片
function consoleData(c) {
  return c.load ? st(c).data : st(c).console.data
}
function consoleOutput(c) {
  const s = st(c)
  if (c.load && s.console.cleared) return ''
  if (!c.load && s.console.cleared) return ''
  const src = consoleData(c)
  if (!src) return ''
  const path = c.result_path || 'text'
  let v = vget(src, path)
  if (Array.isArray(v)) v = v.join('\n')
  if ((v === undefined || v === null || v === '') && path === 'text') {
    const l = vget(src, 'lines')
    if (Array.isArray(l)) v = l.join('\n')
    else if (l) v = String(l)
  }
  if (v === undefined || v === null || v === '') {
    // 明确指定了输出路径就以该字段为准（如防火墙原始规则 sections[0].text）：空就是没有
    if (path !== 'text') return ''
    if (src.note) return String(src.note)
    // 结构化结果（如 diag sysinfo）没有 text 字段：按 JSON 展示，别让控制台空白
    if (typeof src === 'object' && Object.keys(src).length) return JSON.stringify(src, null, 2)
    return ''
  }
  return String(v)
}
function consoleErr(c) {
  // load 模式的错误已经由卡片顶部 alert 统一展示，避免同一句报错出现两次
  return c.load ? '' : st(c).console.err
}
function consoleAt(c) {
  return c.load ? st(c).ts : st(c).console.at
}
function consoleMetaVal(c, m) {
  const src = consoleData(c)
  if (!src) return ''
  return fmt(vget(src, m.key), m.format)
}
function consoleReady(c) {
  return !c.requires_sel || !!selection.row
}
function consoleRefresh(c) {
  if (c.load) {
    st(c).console.cleared = false
    loadCard(c, null, true)
  } else if (c.submit) {
    runConsole(c, null, true)
  }
}
function consoleClear(c) {
  const s = st(c)
  s.console.cleared = true
  s.console.out = ''
  s.console.data = null
  if (!c.load) s.console.touched = false
}
function toggleConsolePause(c) {
  const s = st(c)
  if (!c.load) return
  s.console.paused = !s.console.paused
  if (s.console.paused) {
    if (useBus() && subscribedKeys.has(subKey(c))) {
      busOf().unsubscribe(subKey(c))
      subscribedKeys.delete(subKey(c))
    }
    stopTimer(refreshTimers, cardKey(c))
    stopTimer(resultTimers, cardKey(c))
  } else {
    loadCard(c, null, true)
  }
}
async function runConsole(c, preset, validate) {
  if (c.requires_sel && !selection.row) {
    ElMessage.warning('请先在列表中选择对象')
    return
  }
  const s = st(c)
  if (preset && preset.set) {
    for (const k of Object.keys(preset.set)) s.form[k] = preset.set[k]
  }
  if (validate) {
    const ref = formRefs[cardKey(c)]
    if (ref) {
      const ok = await ref.validate().then(() => true).catch(() => false)
      if (!ok) return
    }
    for (const f of visibleFields(c)) {
      if (!f.required) continue
      const v = s.form[f.key]
      if (v === undefined || v === null || v === '') {
        ElMessage.warning((f.label || f.key) + '不能为空')
        return
      }
    }
  }
  const params = {}
  for (const f of visibleFields(c)) {
    if (s.form[f.key] !== undefined && (s.form[f.key] !== '' || f.send_empty === true)) params[f.key] = s.form[f.key]
  }
  Object.assign(params, resolve(c.params || {}, null, s.form))
  if (preset && preset.set) {
    for (const k of Object.keys(preset.set)) params[k] = preset.set[k]
  }
  if (preset && preset.params) Object.assign(params, resolve(preset.params, null, s.form))
  if (c.confirm && !preset) {
    try {
      await ElMessageBox.confirm(fillText(c.confirm, null, s.form), c.title || '确认', { type: 'warning' })
    } catch (e) { return }
  }
  s.console.running = true
  s.console.err = ''
  s.console.cleared = false
  try {
    const r = await call(c.submit, params, c.submit_plugin, c.write === true)
    if (!r || r.ok !== true) {
      const msg = (r && r.error) || '执行失败'
      s.console.err = msg
      setReceipt(c, false, (preset ? preset.label : (c.submit_text || '执行')) + '失败：' + msg,
        { kind: 'console', preset })
      return
    }
    s.console.data = r.data || {}
    s.console.at = Date.now()
    s.console.touched = true
    s.ts = Date.now()
    setReceipt(c, true, (preset ? preset.label : (c.submit_text || '执行')) + '完成')
    // 提交类操作后同插件的其它卡片（列表/统计）跟着刷新
    for (const card of props.cards) {
      if (card !== c && card.load && card.type !== 'console') loadCard(card, null, true)
    }
  } catch (e) {
    const msg = e.message || String(e)
    s.console.err = msg
    setReceipt(c, false, '执行失败：' + msg, { kind: 'console', preset })
  } finally {
    s.console.running = false
  }
}

// ------------------------------------------------------------ 危险配置回滚倒计时
function startRollback(c, params, resultData) {
  const rb = c.rollback
  if (!rb) return
  const sec = Number(vget(resultData || {}, rb.seconds_key || 'rollback_sec')) || 0
  if (sec <= 0) return
  const s = st(c)
  const target = params && rb.target_key && params[rb.target_key] !== undefined
    ? String(params[rb.target_key]) : ''
  s.rollback = { active: true, deadline: Date.now() + sec * 1000, remaining: sec, target, cfg: c.rollback }
  const key = cardKey(c)
  const old = rollbackTimers.get(key)
  if (old) clearInterval(old)
  const t = setInterval(() => {
    const cur = st(c).rollback
    if (!cur) { clearInterval(t); rollbackTimers.delete(key); return }
    const left = Math.max(0, Math.ceil((cur.deadline - Date.now()) / 1000))
    cur.remaining = left
    if (left <= 0) {
      cur.active = false
      clearInterval(t)
      rollbackTimers.delete(key)
    }
  }, 500)
  rollbackTimers.set(key, t)
}
function stopRollback(c) {
  const key = cardKey(c)
  const t = rollbackTimers.get(key)
  if (t) { clearInterval(t); rollbackTimers.delete(key) }
  st(c).rollback = null
}
const activeRollback = computed(() => {
  for (const c of props.cards || []) {
    const r = st(c).rollback
    if (r && r.active) return { c, r }
  }
  return null
})
async function doRollbackOp(c, which) {
  const cur = st(c).rollback
  const cfg = (cur && cur.cfg) || {}
  const op = which === 'keep' ? cfg.keep_op : cfg.rollback_op
  if (!op) { stopRollback(c); return }
  if (which === 'rollback') {
    try {
      await ElMessageBox.confirm(cfg.rollback_confirm || '立即回滚配置？管理连接可能短暂中断。', '回滚配置', { type: 'warning' })
    } catch (e) { return }
  }
  try {
    const r = await call(op, resolve(cfg.params || {}, null, st(c).form))
    if (!r || r.ok !== true) {
      const msg = (r && r.error) || '操作失败'
      setReceipt(c, false, (which === 'keep' ? (cfg.keep_text || '保留配置') : (cfg.rollback_text || '回滚配置')) + '失败：' + msg,
        { kind: 'rollback', which })
      ElMessage.error(msg)
      return
    }
    ElMessage.success(which === 'keep' ? (cfg.keep_success || '已保留配置') : (cfg.rollback_success || '已回滚'))
    setReceipt(c, true, which === 'keep' ? (cfg.keep_success || '已保留配置') : (cfg.rollback_success || '已回滚'))
    stopRollback(c)
    for (const x of props.cards || []) {
      if (x.load) loadCard(x, null, true)
    }
  } catch (e) {
    const msg = e.message || String(e)
    setReceipt(c, false, '操作失败：' + msg)
    ElMessage.error(msg)
  }
}


// 支持 a.b、sections[0].text 两种写法：插件的 data_path 两种都在用
function vget(obj, path) {
  if (!obj || !path) return ''
  let cur = obj
  const parts = String(path).replace(/\[(\d+)\]/g, '.$1').split('.')
  for (const part of parts) {
    if (cur == null) return ''
    cur = cur[part]
  }
  return cur
}

const bytes = fmtBytes
function fmt(v, format, col) {
  // 布尔列拿不到值（如非 root 时读不到 /etc/shadow）要说「未知」，不要显示成 —
  if ((v === null || v === undefined) && format === 'bool') return '未知'
  if (v === null || v === undefined || v === '') return '—'
  if (format === 'bytes') return bytes(v)
  if (format === 'time_ms') return new Date(Number(v)).toLocaleString()
  if (format === 'ms') return (Number(v) || 0) + ' ms'
  if (format === 'bool') return v ? '是' : '否'
  if (format === 'percent' || format === 'progress') {
    const n = Number(v) || 0
    return (Number.isInteger(n) ? String(n) : n.toFixed(1)) + '%'
  }
  // 采集接口里的内存/容量字段多是 KB，直接按字节显示会差三个数量级
  if (format === 'kbytes') return bytes((Number(v) || 0) * 1024)
  if (format === 'duration') {
    let sec = Math.max(0, Number(v) || 0)
    const d = Math.floor(sec / 86400); sec %= 86400
    const h = Math.floor(sec / 3600); sec %= 3600
    const m = Math.floor(sec / 60)
    if (d) return d + ' 天 ' + h + ' 小时'
    if (h) return h + ' 小时 ' + m + ' 分'
    return m + ' 分'
  }
  // 状态码映射必须排在 tag 之前，否则 {"format":"tag","map":{"S":"睡眠"}}
  // 只会渲染出字母 S
  if (col && col.map && col.map[v] !== undefined) return col.map[v]
  if (format === 'tag') {
    if (typeof v === 'boolean') return v ? '是' : '否'
    if (v === 'yes' || v === 1) return '是'
    if (v === 'no' || v === 0) return '否'
    return String(v)
  }
  return String(v)
}
function statNum(v) {
  const n = Number(v)
  return Number.isFinite(n) ? n : 0
}
function statPct(c, it) {
  const d = st(c).data || {}
  if (it.percent_of) {
    const total = statNum(vget(d, it.percent_of))
    const val = statNum(vget(d, it.key))
    if (total <= 0) return 0
    const p = Math.round((val / total) * 100)
    return Math.max(0, Math.min(100, p))
  }
  return Math.max(0, Math.min(100, Math.round(statNum(vget(d, it.key)))))
}
// 用颜色表示告警级别，不传 status：Element 的 status='exception' 会把百分比文本替换成 ✕ 图标
function pctColor(p, it) {
  const n = Number(p) || 0
  if (it && it.danger_at !== undefined && n >= Number(it.danger_at)) return 'var(--el-color-danger)'
  if (it && it.warn_at !== undefined && n >= Number(it.warn_at)) return 'var(--el-color-warning)'
  return 'var(--el-color-primary)'
}
function pctNumber(v) {
  const n = Number(v)
  if (!Number.isFinite(n)) return 0
  return Math.max(0, Math.min(100, Math.round(n)))
}
// 键值（el-descriptions）：数值格式化沿用插件 schema 的 fmt。
function kvItemText(c, it) {
  return fmt(vget(st(c).data, it.key), it.format, it)
}
function kvItemSub(c, it) {
  if (!it.sub_key) return ''
  return fmt(vget(st(c).data, it.sub_key), it.sub_format || it.format, it)
}
function kvToneStyle(it) {
  const style = {}
  if (it.tone === 'danger') style.color = 'var(--el-color-danger)'
  else if (it.tone === 'warn' || it.tone === 'warning') style.color = 'var(--el-color-warning)'
  else if (it.tone === 'ok') style.color = 'var(--el-color-success)'
  return style
}

function tagType(v) {
  if (v === null || v === undefined) return 'warning'
  if (v === true || v === 1 || v === 'yes') return 'success'
  if (v === false || v === 0 || v === 'no') return 'info'
  // 常见状态词也上色：服务表靠颜色一眼区分运行/停止/失败
  const s = String(v).toLowerCase()
  if (s === 'active' || s === 'enabled' || s === 'running' || s === 'ok') return 'success'
  if (s === 'failed' || s === 'error' || s === 'masked') return 'danger'
  if (s === 'inactive' || s === 'disabled' || s === 'dead' || s === 'static' || s === '-') return 'info'
  // 进程状态码（ps 风格）
  if (s === 'r') return 'success'
  if (s === 'd' || s === 'z' || s === 'x') return 'danger'
  if (s === 's' || s === 'i') return 'info'
  if (s === 't') return 'warning'
  // 服务状态用中文展示，颜色也要跟上（map 后的值到这里）
  if (s === '运行中' || s === '已启用') return 'success'
  if (s === '已停止' || s === '已禁用' || s === '静态' || s === '—') return 'info'
  if (s === '失败' || s === '已屏蔽') return 'danger'
  if (s === '启动中' || s === '停止中' || s === '重载中' || s === '间接') return 'warning'
  return ''
}
// 可选卡片：没有内容就整张不渲染（例如「提示」只在 shadow 读不到时出现）
function showCard(c) {
  if (!c.hide_when_empty) return true
  const s = st(c)
  if (s.err) return true
  if (!s.data) return false
  return !!textOf(c)
}
// 结构化结果的取数：默认 items，插件可改 result_table.path
function resultAllRows(c) {
  const t = c.result_table
  if (!t || !st(c).result) return []
  const v = vget(st(c).result, t.path || 'items')
  return Array.isArray(v) ? v : []
}
function resultRows(c) {
  const all = resultAllRows(c)
  const start = (st(c).page - 1) * pageSize(c)
  return all.slice(start, start + pageSize(c))
}
// 结果行里的动作要按行判断：没有 when 表示每行都有；
// 有 when（如 ssh_open=true）只在该行成立时出现，不能整列都挂上。
function resultActions(c, row) {
  const t = c.result_table
  if (!t) return []
  return (t.actions || []).filter((a) => {
    if (a.perm && !props.isLocal && !can(a.perm)) return false
    if (row && a.when && !matchWhen(a.when, row)) return false
    return true
  })
}
// ------------------------------------------------------------ 已登记标注
// 结果表声明 known 后，按 relay 的部署库标注每一行（设备插件看不到这份数据）。
// 只读，不写设备；没有 deploy.read 时整列不出现，而不是显示一排「新主机」。
const knownHosts = ref(null)
let knownLoading = false
async function refreshKnownHosts() {
  if (props.isLocal || !can('deploy.read')) { knownHosts.value = new Set(); return }
  if (knownLoading) return
  knownLoading = true
  try {
    const r = await Api.get('/api/v1/deploy/hosts')
    const set = new Set()
    for (const h of (r && r.items) || []) set.add(h.host + ':' + Number(h.port || 22))
    knownHosts.value = set
  } catch (e) {
    knownHosts.value = new Set()
  } finally {
    knownLoading = false
  }
}
function isKnown(c, row) {
  const k = c && c.result_table && c.result_table.known
  if (!k || !knownHosts.value) return false
  const host = row[k.host_key || 'host']
  if (!host) return false
  const port = k.port !== undefined ? k.port : (row[k.port_key || 'port'] || 22)
  return knownHosts.value.has(String(host) + ':' + Number(port))
}

// 结果里的「接入」这类动作不在设备上执行：交给管理台打开部署对话框。
// 插件只声明 client + params，渲染器负责把行数据代进去。
function runClientAction(c, a, row) {
  emit('client-action', { name: a.client, params: resolve(a.params, row, st(c).form) })
}
// 长任务（nmap）：poll 到 done 就停，继续轮询只会让设备白跑
function resultFinished(c) {
  const d = st(c).result
  if (!d) return false
  if (c.result_done_field ? d[c.result_done_field] : d.done) return true
  return d.state === 'done' || d.state === 'error' || d.state === 'cancelled'
}
// 作业还在跑：running / cancelling / 没有终态时才算忙；
// idle 是「还没有作业」，不算忙，也不给停止按钮。
function resultBusy(c) {
  const d = st(c).result
  if (!d) return false
  if (resultFinished(c)) return false
  return d.state !== 'idle'
}
// 停止作业：先让设备杀进程组，再拉一次终态把结果区收敛到 cancelled
async function cancelResult(c) {
  const s = st(c)
  if (s.cancelling) return
  s.cancelling = true
  try {
    const r = await call(c.cancel_op, resultParams(c, s.resultParams))
    if (!r || r.ok !== true) {
      setReceipt(c, false, '停止失败：' + ((r && r.error) || '设备没有响应'),
        { kind: 'action', a: { label: '停止', op: c.cancel_op, params: s.resultParams }, row: null })
      ElMessage.error((r && r.error) || '停止失败')
      return
    }
    setReceipt(c, true, '已请求停止，等待设备收尾')
    // 终态由 result_op 轮询带回来；这里主动拉一次，避免用户以为没反应
    const q = c.result_op || c.submit
    const t = await call(q, resultParams(c, s.resultParams))
    if (t && t.ok === true) {
      s.page = 1
      s.result = t.data || {}
      if (resultFinished(c)) stopResult(c)
    }
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    s.cancelling = false
  }
}

function resultText(c) {
  const d = st(c).result
  if (!d) return ''
  const v = vget(d, c.result_key || 'text')
  if (Array.isArray(v)) return v.join('\n')
  if (v !== '' && v !== null && v !== undefined) return String(v)
  // 输出为空但接口给了说明（例如设备没保留 journal）：显示说明，不要甩一坨 JSON
  if (d.note) return String(d.note)
  return JSON.stringify(d, null, 2)
}
function textOf(c) {
  const d = st(c).data
  if (!d) return ''
  const path = c.key || c.data_path
  const v = vget(d, path)
  if (Array.isArray(v)) return v.join('\n')
  if (v !== '' && v !== null && v !== undefined) return String(v)
  // 明确指定了字段就以字段为准：字段为空时不要把整个对象打印出来
  if (path) return ''
  return typeof d === 'string' ? d : JSON.stringify(d, null, 2)
}
// 筛选选项来自同一张卡片的返回（gpio 的 chips、i2c 的 buses、wifi 的 interfaces），
// 不需要插件再单独提供一个「选项」op。
function filterOptions(c) {
  const f = c.filter || {}
  if (f.options) return f.options
  // options_load 的返回是整份数据（如 {rows:[...]}），按 options_from 取数组
  const arr = (vget(st(c).options, f.options_from) || vget(st(c).data, f.options_from) || [])
  return arr.map((x) => ({
    label: String(x[f.option_label] !== undefined ? x[f.option_label] : (x.label || x.name || x)),
    value: f.option_value ? x[f.option_value] : (x.value !== undefined ? x.value : (x.id !== undefined ? x.id : x)),
  }))
}
// 搜索输入：本地搜索只影响当前页，翻页即可，不用请求；
// 服务端搜索要防抖 350ms 再取，避免每敲一个字符就打一次设备。
const searchTimers = new Map()
function onSearch(c) {
  const s = st(c)
  s.page = 1
  if (!c.search || !c.search.server) return
  const key = cardKey(c)
  clearTimeout(searchTimers.get(key))
  searchTimers.set(key, setTimeout(() => {
    searchTimers.delete(key)
    loadCard(c)
  }, Number(c.search.debounce) || 350))
}

function onFacet(c) {
  st(c).page = 1
}
function onFilter(c) {
  const s = st(c)
  s.page = 1
  if (c.type === 'tree') s.treePath = ''
  if (c.lazy && !s.started) return
  loadCard(c)
}
function initFilter(c) {
  const f = c.filter
  const s = st(c)
  if (!f || s.filter !== '') return false
  const opts = filterOptions(c)
  if (!opts.length) return false
  // 有默认值就直接用：连接范围（仅监听/全部）这类不需要用户先选一次
  if (f.default !== undefined) {
    s.filter = f.default
    return false
  }
  // 只有声明了 auto_first 才自动选第一个：扫描类操作（总线探测、射频扫描）
  // 不该因为选项只有一个就被自动触发。
  if (f.auto_first) {
    s.filter = opts[0].value
    return true
  }
  return false
}

// ---- 目录统计卡片 ----
function treeRoot(c) {
  const d = st(c).data || {}
  return d.path || (c.load_params && c.load_params.mount) || ''
}
// 快照里的 d 字段固定为 0（服务端只给扁平路径），层级要靠路径判断：
// 只保留当前根的「直接子目录」，否则点进一层会把整棵子树平铺出来。
function directChild(base, p) {
  if (!base || !p) return false
  const root = base === '/' ? '' : base.replace(/\/$/, '')
  if (!p.startsWith(root + '/')) return false
  const rel = p.slice(root.length + 1)
  return rel !== '' && rel.indexOf('/') < 0
}
function treeAllRows(c) {
  const d = st(c).data || {}
  const base = (st(c).treePath || treeRoot(c) || '').replace(/\/$/, '') || '/'
  const rows = (d.nodes || [])
    .filter((n) => (n.t === 'd' || n.t === 'f' || n.t === 'o') && directChild(base, n.p))
    .map((n) => {
      const agg = n.t === 'o'
      const isFile = n.t !== 'd'
      let name = String(n.p || '')
      const prefix = base === '/' ? '/' : base + '/'
      if (base && name.startsWith(prefix)) name = name.slice(prefix.length)
      // 聚合节点用 \x01files 表示「其余小文件」，把控制字符换成可读说明
      if (agg || name.indexOf('\u0001') >= 0) {
        name = n.n ? `其余文件 ${n.n} 项` : '其余文件'
      }
      return Object.assign({}, n, { __name: name, __file: isFile })
    })
  // 目录在前、文件在后，各自按大小降序；du 口径下这一层最大的子树/文件一眼可见
  rows.sort((a, b) => (a.__file ? 1 : 0) - (b.__file ? 1 : 0) || (Number(b.b) || 0) - (Number(a.b) || 0))
  return rows
}
function treeRows(c) {
  const all = treeAllRows(c)
  const start = (st(c).page - 1) * pageSize(c)
  return all.slice(start, start + pageSize(c))
}
function treeInfo(c) {
  const d = st(c).data || {}
  return { entries: d.entries || 0, bytes: d.bytes || 0, state: d.state || '', truncated: !!d.truncated }
}
function treeEmptyText(c) {
  const s = st(c)
  if (s.err) return '未能读取'
  if (!s.started) return '选择挂载点后点「开始扫描」'
  return c.empty || '这一层没有子项'
}
function treeStateText(c) {
  if (!st(c).started) return '未扫描'
  const stt = treeInfo(c).state
  if (stt === 'done') return '已完成'
  if (stt === 'running') return '扫描中'
  if (stt === 'queued' || stt === 'starting') return '排队中'
  return st(c).loading ? '读取中' : '就绪'
}
function treeStateType(c) {
  if (!st(c).started) return 'info'
  const stt = treeInfo(c).state
  if (stt === 'done') return 'success'
  if (stt === 'running' || stt === 'queued' || stt === 'starting') return 'warning'
  return 'info'
}
function treeEnter(c, row) {
  if (!row || row.t !== 'd') return
  st(c).treePath = row.p
  st(c).page = 1
  loadCard(c)
}
function treeUp(c) {
  const s = st(c)
  // 以用户选中的挂载点为根：筛选项会覆盖 load_params.mount，返回上级到根即停止
  const sel = s.filter || (c.load_params && c.load_params.mount) || '/'
  const mount = String(sel).replace(/\/$/, '') || '/'
  const cur = (s.treePath || '').replace(/\/$/, '')
  s.page = 1
  if (!cur || cur === mount) {
    s.treePath = ''
    return loadCard(c)
  }
  const cut = cur.lastIndexOf('/')
  const parent = cut > 0 ? cur.slice(0, cut) : ''
  s.treePath = parent.length > mount.length ? parent : ''
  loadCard(c)
}
function treeStart(c) {
  const s = st(c)
  // 没选挂载点就点扫描会按默认值扫整块盘，单核设备会被拖住，必须显式选
  if (c.filter && !s.filter) {
    ElMessage.warning('请先选择挂载点')
    return
  }
  s.started = true
  s.page = 1
  loadCard(c)
}
function treeRescan(c) {
  const s = st(c)
  s.started = true
  s.page = 1
  loadCard(c, { force: 1 })
}
// 扫描中：排队/启动/运行都算忙，才给「取消」
function isTreeBusy(c) {
  const v = treeInfo(c).state
  return v === 'running' || v === 'queued' || v === 'starting'
}
// 取消后必须退订并回到未扫描：再发一次 load 会让 acquire 重新起任务
async function cancelTree(c) {
  const s = st(c)
  s.cancelling = true
  try {
    const r = await call(c.cancel_op, cardParams(c))
    if (!r || r.ok !== true) {
      s.err = (r && r.error) || '取消失败'
      return
    }
    if (useBus() && subscribedKeys.has(subKey(c))) {
      busOf().unsubscribe(subKey(c))
      subscribedKeys.delete(subKey(c))
    }
    stopTimer(refreshTimers, cardKey(c))
    s.started = false
    s.treePath = ''
    s.page = 1
    s.data = null
    s.loading = false
    setReceipt(c, true, '已取消扫描')
  } catch (e) {
    s.err = e.message || String(e)
  } finally {
    s.cancelling = false
  }
}

function rawRows(c) {
  const d = st(c).data
  const v = variantOf(c)
  // 变体表的数据路径在变体里（tcp.entries / udp.entries …），
  // 卡片本身没有 data_path，漏掉这里表格会永远是空的
  const path = (v && v.data_path) || c.data_path
  const arr = path ? vget(d, path) : d
  return Array.isArray(arr) ? arr : []
}
function rows(c) {
  let list = rawRows(c)
  // sel_filter：按页面选中行的同名字段过滤（接口→地址/路由/邻居）
  if (c.sel_filter && selection.row) {
    const fld = typeof c.sel_filter === 'string' ? c.sel_filter : (c.sel_filter.field || 'ifname')
    const val = selection.row[fld]
    if (val !== undefined && val !== null && val !== '') {
      list = list.filter((r) => r && String(r[fld]) === String(val))
    }
  }
  if (c.facets && c.facets.length) {
    const picked = st(c).facets
    list = list.filter((r) => c.facets.every((f) => {
      const v = picked[f.key]
      if (v === '' || v === undefined || v === null) return true
      return String(r && r[f.key]) === String(v)
    }))
  }
  const q = String(st(c).q || '').trim().toLowerCase()
  if (!q || !c.search || c.search.server) return list
  const keys = (c.search.keys && c.search.keys.length) ? c.search.keys : null
  return list.filter((r) => {
    if (!r || typeof r !== 'object') return false
    const ks = keys || Object.keys(r)
    for (const k of ks) {
      const v = r[k]
      if (v === null || v === undefined || typeof v === 'object') continue
      if (String(v).toLowerCase().includes(q)) return true
    }
    return false
  })
}
// 数据刷新后同步页面选择：同一张表刷新时按 key 找回新行对象，首次加载可自动选中第一行
function syncSelection(c) {
  if (!(c.select || c.auto_select)) return
  const list = rawRows(c)
  if (!list.length) return
  if (selection.from === cardKey(c) && selection.key) {
    const hit = list.find((r) => selKeyOf(c, r) === selection.key)
    if (hit) { selection.row = hit; return }
  }
  if (c.auto_select && !selection.row) onSelectRow(c, list[0])
}

// 统一每页 10 行：页面内不做二次滚动，超出用分页。
const PAGE_SIZE = 10
function pageSize() { return PAGE_SIZE }
function tableSkeletonRows(c) { return Math.min(pageSize(c), 8) }
// 服务端分页时 total 由插件给出（不同接口字段不同：matched / total / …）
// 某些列在非 root 下整列为空（网络快照的进程/PID）：整列隐藏，比一列—好看
function columnsOf(c) {
  const v = variantOf(c)
  let cols = (v && v.columns) || c.columns || []
  // phone_hide：手机上放不下的次要列（如「开机」「启动时间」）先不显示。
  // 注意要在缓存之外过滤：缓存是「哪些列整列为空」，与屏幕宽度无关，
  // 先按手机过滤再缓存会让桌面端也跟着丢列。
  const phoneCols = (list) => (isPhone.value ? list.filter((x) => !x.phone_hide) : list)
  if (!c.hide_empty_columns) return phoneCols(cols)
  const s = st(c)
  // 列集合按第一次加载的数据定下来，翻页时不要忽隐忽现
  if (s.cols) return phoneCols(s.cols)
  if (!s.data) return phoneCols(cols.filter((col) => col.filler))
  const list = rawRows(c)
  // 没有行就无法判断「整列为空」：全显示。切变体时新数据还没回来，
  // 这里如果按空列表过滤会把表头整片抹掉。
  if (!list.length) return phoneCols(cols)
  // 只有带 hide_if_empty 的列才参与「整列隐藏」：进程/PID 在非 root 时整列为空，
  // 隐藏比一列「—」干净；路径、地址等主数据列即使当前页大多为空也始终保留
  //（分页数据只看第一页，不能据此判断整列为空）。
  const min = Math.max(2, Math.ceil(list.length * 0.2))
  s.cols = cols.filter((col) => {
    if (col.filler) return true
    if (!col.hide_if_empty) return true
    let filled = 0
    for (const r of list) {
      const v = r[col.key]
      if (v !== null && v !== undefined && v !== '') filled++
    }
    return filled >= min
  })
  return phoneCols(s.cols)
}
// 表格列宽都是固定值时，Element 会保留剩余空白，表格右半边空着很难看。
// 规则：把「最宽的名字/地址列」（声明了 min_width 且最大的那个）设为弹性列，
// 让它吃掉剩余宽度；没有这种列时退化为最后一列。操作列仍固定在右侧。
function flexKey(c) {
  // 手机上不让某一列吃掉剩余宽度：卡片只有 314px 宽时，弹性列会把后面的
  // 端口/状态整列推到屏幕外，用户只看到半张表。这里保持各列声明宽度，
  // 由 .plg-table-wrap 横向滚动（并给出「左右滑动」提示）。
  if (isPhone.value) return ''
  const all = columnsOf(c)
  const cols = all.filter((x) => !x.filler)
  if (!cols.length) return ''
  let best = null
  let bestW = -1
  for (const x of cols) {
    const w = Number(x.min_width || 0)
    if (w > bestW) { bestW = w; best = x }
  }
  if (best && bestW > 0) return best.key
  // 没有声明弹性列：插件放了 filler 就交给它吃空白（短列保持紧凑），
  // 否则让最后一列伸展，至少不留半张空表。
  if (all.some((x) => x.filler)) return ''
  return cols[cols.length - 1].key
}

// 列可以声明 phone_width：同一列在手机上用更窄的宽度。
// 地址、路径这类桌面需要宽的列，在 314px 的卡片里给 260 会把端口/状态整列挤出去。
function colW(col) { return isPhone.value && col.phone_width ? col.phone_width : col.width }
function colMW(col) {
  if (isPhone.value && col.phone_width) return col.phone_width
  return col.min_width
}

// 列宽合计：手机上超过可视宽度就要提示可以横向滑动，否则看起来像被裁掉了
function columnsWidth(c) {
  return columnsOf(c).filter((x) => !x.filler)
    .reduce((n, x) => n + Number(colW(x) || colMW(x) || 120), 0)
}

// 手机上把表格宽度锁成「列宽之和」：只给 min-width 时 Element 会把富余宽度
// 摊给唯一没有 width 的列（如本地地址），把端口/状态整列推出可视区。
// 列很少（<320px）时交回 100%，别留下半张空表。
function phoneTableStyle(c) {
  if (!isPhone.value) return null
  const w = columnsWidth(c)
  return w >= 320 ? { width: w + 'px', minWidth: w + 'px' } : null
}

function totalOf(c) {
  if (!c.server_page) return rows(c).length
  const v = variantOf(c)
  const n = Number(vget(st(c).data, (v && v.total_path) || c.total_path || 'total')) || 0
  return n || rows(c).length
}
function pageRows(c) {
  const s = st(c)
  let arr = rows(c).slice()
  if (!c.server_page && s.sort) {
    const { prop, order } = s.sort
    arr.sort((a, b) => {
      const x = a[prop], y = b[prop]
      if (typeof x === 'number' && typeof y === 'number') return order === 'ascending' ? x - y : y - x
      return order === 'ascending'
        ? String(x).localeCompare(String(y))
        : String(y).localeCompare(String(x))
    })
  }
  if (c.server_page) return arr
  const start = (s.page - 1) * pageSize(c)
  return arr.slice(start, start + pageSize(c))
}
function onSort(c, e) {
  const s = st(c)
  s.sort = e && e.order ? { prop: e.prop, order: e.order } : null
  s.page = 1
  if (c.server_page) loadCard(c)
}
function onPage(c, p) {
  st(c).page = p
  if (c.server_page) loadCard(c)
}
// 卡片在宽屏上的占列数：表格/目录树/流/说明文字需要整行，键值与表单可以并排。
// 插件可以用 span:1|2 显式覆盖；只有「紧邻的下一张也是半宽」才留在半宽，
// 否则单独占半行会在右侧留一大块空白（如网络快照的汇总 kv 后面跟着整行表格）。
const spanOf = computed(() => {
  const list = props.cards || []
  const m = new Map()
  const base = (c) => {
    if (c.span === 1 || c.span === 2) return Number(c.span)
    const t = c.type || ''
    if (t === 'table' || t === 'tree' || t === 'stream' || t === 'text' || t === 'console' || t === 'fs' || t === 'tabs') return 2
    if (t === 'kv') return (c.items || []).length > 6 ? 2 : 1
    if (t === 'form') return (c.fields || []).length >= 6 ? 2 : 1
    return 1
  }
  for (let i = 0; i < list.length; i++) {
    const c = list[i]
    let w = list.length === 1 ? 2 : base(c)
    if (w === 1) {
      const next = list[i + 1]
      if (next && base(next) === 1) {
        m.set(cardKey(next), 1)
        i++
      }
      else {
        w = 2
      }
    }
    m.set(cardKey(c), w)
  }
  return m
})
function cardSpan(c) {
  return spanOf.value.get(cardKey(c)) || 1
}

function kvColumns(c) {
  const n = Number(c.columns) || 2
  if (isPhone.value) return 1
  // 半宽卡片放 3 列表述会把标签压成一行两个字，降成 2 列
  return cardSpan(c) === 1 ? Math.min(n, 2) : n
}
function actionWidth(c) {
  // 手机端操作列是下拉按钮，固定窄宽
  if (isPhone.value) return 72
  if (c.action_width) return c.action_width
  const n = (c.actions || []).length + (c.row_edit ? 1 : 0) + (c.row_detail ? 1 : 0)
  return Math.min(90 + n * 56, 340)
}
function fieldCondMatch(cond, form) {
  if (!cond) return true
  if (Array.isArray(cond.all)) return cond.all.every((x) => fieldCondMatch(x, form))
  if (Array.isArray(cond.any)) return cond.any.some((x) => fieldCondMatch(x, form))
  if (!cond.field) return true
  const v = String(form[cond.field])
  if (Array.isArray(cond.in)) return cond.in.map(String).includes(v)
  if (Array.isArray(cond.not_in)) return !cond.not_in.map(String).includes(v)
  if (cond.not_equals !== undefined) return v !== String(cond.not_equals)
  return v === String(cond.equals)
}
function visibleFields(c) {
  const f = st(c).form || {}
  return (c.fields || []).filter((x) => !x.show_if || fieldCondMatch(x.show_if, f))
}
// ------------------------------------------------------------ 表单 AI 辅助
// 表单在 schema 里声明 ai_form（提示词库里已有的 form-key），字段右侧就有 ✦；
// 老页面里的 sysop.* 提示词原样复用，不再为插件另写一份提示词。
// 表单里的字段定义本来就是给模型看的（key/label/type/范围/候选）。
// 提示词库里只有填表规则，具体有哪些字段由当前卡片决定，所以这里带上；
// ai_skip 的字段（接口、目标网段）不进模型，免得它猜。
function aiFieldsOf(c) {
  const out = []
  for (const f of visibleFields(c)) {
    if (f.ai_skip) continue
    const o = { key: f.key, label: f.label, required: !!f.required, hint: f.hint || '' }
    const t = f.type || 'text'
    if (t === 'number') {
      o.type = 'int'
      if (f.min != null) o.min = f.min
      if (f.max != null) o.max = f.max
    } else if (t === 'switch') {
      o.type = 'bool'
    } else if (t === 'multi_select' || t === 'checkbox_group') {
      o.type = 'list'
      o.options = optionsOf(c, f).map((x) => String(x.value))
    } else if (t === 'select' || t === 'radio') {
      o.type = 'enum'
      o.options = optionsOf(c, f).map((x) => String(x.value))
    } else {
      o.type = 'text'
    }
    out.push(o)
  }
  return out
}

function aiFormOf(c, f) {
  if (f.ai_skip) return ''
  return f.ai_form || c.ai_form || ''
}
// 字段名与提示词不一致时用 ai_focus 指向提示词里的键（如 rollback_sec → rollback）
function aiFocusOf(f) {
  return f.ai_focus || f.key
}
// 提示词里引用的是 context.interfaces / chains / processes，插件采集的字段名不同，
// 这里按用途给一份别名，模型拿到的上下文与老页面一致。
function aiContext(c) {
  const d = st(c).data
  if (!d || typeof d !== 'object') return { devid: props.devid }
  const out = { ...d, devid: props.devid }
  const rows = Array.isArray(d.rows) ? d.rows : []
  if (!out.interfaces) {
    const ifs = rows.map((r) => r.ifname).filter(Boolean)
    if (ifs.length) out.interfaces = ifs
  }
  if (!out.processes) {
    const pids = rows.map((r) => r.pid).filter((x) => x !== undefined)
    if (pids.length) out.processes = pids
  }
  if (!out.chains) {
    const ids = rows.map((r) => r.id).filter(Boolean)
    if (ids.length) out.chains = ids
  }
  return out
}
function applyAi(c, payload) {
  const s = st(c)
  const got = (payload && payload.fields) || {}
  // 记下建议原值：提交时对比用户改了什么，用于提示词质量统计
  rememberAssist(c.ai_form, payload && payload.id, got)
  const map = c.ai_map || {}
  let n = 0
  for (const f of visibleFields(c)) {
    const src = Object.keys(map).find((k) => map[k] === f.key)
    const focus = f.ai_focus || ''
    const raw = got[f.key] !== undefined ? got[f.key]
      : (focus && got[focus] !== undefined ? got[focus] : (src ? got[src] : undefined))
    if (raw === undefined) continue
    let v = raw
    // 模型可能把布尔写成 "true"/"false"，开关需要真布尔
    if (f.type === 'switch' && typeof v === 'string') {
      if (v === 'true') v = true
      else if (v === 'false') v = false
    }
    // 数字输入框的校验是 type:number，字符串会判成不合规（"不能小于 0"）
    if (f.type === 'number' && typeof v === 'string' && v.trim() !== '' && !Number.isNaN(Number(v))) {
      v = Number(v)
    }
    s.form[f.key] = v
    n++
  }
  if (!n) {
    ElMessage.warning('建议里没有可填入的字段')
    return
  }
  ElMessage.success((payload && payload.summary) || ('已填入 ' + n + ' 个字段'))
}

function optionsOf(c, f) {
  if (f.options) return f.options
  if (f.options_from) {
    const arr = vget(st(c).data, f.options_from) || []
    const skip = f.options_exclude || []
    let list = arr.map((x) => ({
      label: String(x[f.option_label] !== undefined ? x[f.option_label] : (x.label || x.name || x)),
      value: f.option_value ? x[f.option_value]
        : (x.value !== undefined ? x.value : (x.id !== undefined ? x.id : x)),
    })).filter((o) => !skip.includes(o.value) && !skip.includes(o.label))
    // 同一接口可能有多条地址：下拉里只留一个，避免选项重复
    if (f.options_unique) {
      const seen = new Set()
      list = list.filter((o) => (seen.has(o.value) ? false : (seen.add(o.value), true)))
    }
    return list
  }
  return []
}
// 当前页没有任何行可执行操作时（如状态未知）不显示空的「操作」列
function hasAnyAction(c) {
  return pageRows(c).some((row) => visibleActions(c, row).length > 0)
}

// ------------------------------------------------------------ 名称与备注
// 设备条目的显示名存 relay（sysop_meta），不写设备；插件表只声明 scope 与 key 字段。
// 本地页没有账号体系，也读不到管理端元数据，整块能力在这里关闭。
const META_CMD = -1
const EDIT_CMD = -2
const DETAIL_CMD = -3
const metaDlg = reactive({ open: false, scope: '', key: '', name: '', note: '', saving: false })
// 通用行编辑弹窗（schema 的 row_edit）：字段来自插件声明，校验交给 el-form
const rowEditFormRef = ref(null)
const rowEditDlg = reactive({ open: false, title: '', op: '', params: {}, fields: [], model: {}, saving: false, card: null, row: null })
const rowEditRules = computed(() => {
  const r = {}
  for (const f of rowEditDlg.fields || []) {
    if (f.required) r[f.key] = [{ required: true, message: '请填写' + (f.label || f.key), trigger: 'blur' }]
  }
  return r
})
function canEditRow(c) {
  return !!c.row_edit && opAllowed(c, { op: c.row_edit.op })
}
function onRowCommand(c, row, i) {
  if (i === EDIT_CMD) openRowEdit(c, row)
  else if (i === DETAIL_CMD) onRowClick(c, row, null)
  else if (i === META_CMD) openMeta(c, row)
  else runAction(c, visibleActions(c, row)[i], row)
}
function openRowEdit(c, row) {
  const re = c.row_edit || {}
  const model = {}
  for (const f of re.fields || []) {
    let v = row ? row[f.key] : undefined
    if (v === undefined || v === null) v = f.default
    model[f.key] = v
  }
  Object.assign(rowEditDlg, {
    open: true, title: re.title || '编辑', op: re.op || '', params: re.params || {},
    fields: re.fields || [], model, saving: false, card: c, row,
  })
}
async function submitRowEdit() {
  const refEl = rowEditFormRef.value
  if (refEl) {
    const ok = await refEl.validate().then(() => true).catch(() => false)
    if (!ok) return
  }
  const c = rowEditDlg.card
  if (!c) return
  rowEditDlg.saving = true
  try {
    const params = Object.assign({}, resolve(rowEditDlg.params, rowEditDlg.row, st(c).form), rowEditDlg.model)
    const r = await call(rowEditDlg.op, params)
    if (!r || r.ok !== true) {
      ElMessage.error((r && r.error) || '保存失败')
      return
    }
    rowEditDlg.open = false
    ElMessage.success('已保存')
    if (c.load) await loadCard(c, null, true)
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    rowEditDlg.saving = false
  }
}

function canMeta() {
  return !props.isLocal && !props.transport && can('device.plugin.write')
}
function metaKeyOf(c, row) {
  const v = c.meta_key ? row[c.meta_key] : ''
  return v === undefined || v === null ? '' : String(v)
}
function metaOf(c, row) {
  const k = metaKeyOf(c, row)
  if (!k || !c.meta_scope) return null
  const m = st(c).meta
  return (m && m.get(c.meta_scope + '|' + k)) || null
}
function metaLabel(c, row, raw) {
  const m = metaOf(c, row)
  return (m && m.name) || (raw === undefined || raw === null || raw === '' ? metaKeyOf(c, row) : String(raw))
}
function metaNote(c, row) {
  const m = metaOf(c, row)
  return (m && m.note) || ''
}
function canMetaRow(c, row) {
  return !!c.meta_scope && canMeta() && !!metaKeyOf(c, row)
}
function hasRowOps(c) {
  return ((c.actions || []).length > 0 && hasAnyAction(c)) || pageRows(c).some((row) => canMetaRow(c, row)) || canEditRow(c) || !!c.row_detail
}
// 声明了 meta_scope 但表里没有该字段时，补一列「名称」，把管理台的叫法显示出来
function tableCols(c) {
  const cols = columnsOf(c)
  if (!c.meta_scope || !c.meta_key) return cols
  if (cols.some((x) => x && x.key === c.meta_key)) return cols
  return cols.concat([{ key: '__meta', label: '名称', width: 150 }])
}
async function initMeta(c) {
  if (!c.meta_scope || !canMeta()) return
  const s = st(c)
  if (s.meta) return
  s.meta = new Map()
  try {
    const r = await Api.get('/api/v1/agents/' + encodeURIComponent(props.devid) + '/plugin-meta')
    const m = new Map()
    for (const it of (r && r.items) || []) m.set(it.scope + '|' + it.key, it)
    s.meta = m
  } catch (e) {
    // 读不到只影响显示名，不影响表格本身
  }
}
function openMeta(c, row) {
  const k = metaKeyOf(c, row)
  if (!c.meta_scope || !k) return
  const m = metaOf(c, row)
  metaDlg.scope = c.meta_scope
  metaDlg.key = k
  metaDlg.name = (m && m.name) || ''
  metaDlg.note = (m && m.note) || ''
  metaDlg.open = true
}
async function saveMeta() {
  if (!canMeta() || metaDlg.saving) return
  metaDlg.saving = true
  try {
    await Api.put('/api/v1/agents/' + encodeURIComponent(props.devid) + '/plugin-meta', {
      scope: metaDlg.scope, key: metaDlg.key, name: metaDlg.name, note: metaDlg.note,
    })
    const mkey = metaDlg.scope + '|' + metaDlg.key
    const c = props.cards.find((x) => x.meta_scope === metaDlg.scope)
    if (c) {
      const m = st(c).meta || new Map()
      if (metaDlg.name || metaDlg.note) {
        m.set(mkey, { scope: metaDlg.scope, key: metaDlg.key, name: metaDlg.name, note: metaDlg.note })
      } else {
        m.delete(mkey)
      }
      st(c).meta = new Map(m)
    }
    ElMessage.success(metaDlg.name || metaDlg.note ? '已保存' : '已清除名称与备注')
    metaDlg.open = false
  } catch (e) {
    ElMessage.error(e.message || '保存失败')
  } finally {
    metaDlg.saving = false
  }
}
function matchWhen(w, row) {
  if (!w || !w.field) return true
  const v = String(row[w.field])
  if (Array.isArray(w.in)) return w.in.map(String).includes(v)
  if (Array.isArray(w.not_in)) return !w.not_in.map(String).includes(v)
  if (w.not_equals !== undefined) return v !== String(w.not_equals)
  return v === String(w.equals)
}

function visibleActions(c, row) {
  return (c.actions || []).filter((a) => {
    // perm：动作本身要另一个权限（如「接入」要 deploy.write），没权限就不出现
    if (a.perm && !props.isLocal && !can(a.perm)) return false
    const w = a.when
    if (!w) return true
    // all：多个条件同时成立（如「非 lo 且状态为 up」），单个 when 只能表达一条
    if (Array.isArray(w.all)) return w.all.every((one) => matchWhen(one, row))
    return matchWhen(w, row)
  })
}
// Element 的校验：必填 + 数字范围，交给 el-form 显示，不再自己拼「提交按钮变灰」。
// 结果必须缓存：每次渲染返回新对象会被 el-form 当成「规则变化」重新校验，
// 表现为一进页面所有必填项都标红。
const rulesCache = {}
function rulesOf(c) {
  const key = cardKey(c)
  if (rulesCache[key]) return rulesCache[key]
  const out = {}
  for (const f of c.fields || []) {
    const rs = []
    if (f.required) {
      rs.push({ required: true, message: (f.label || '该项') + '不能为空',
        trigger: f.type === 'select' || f.type === 'switch' ? 'change' : 'blur' })
    }
    if (f.type === 'number') {
      if (f.min !== undefined) rs.push({ type: 'number', min: Number(f.min), message: '不能小于 ' + f.min, trigger: 'blur' })
      if (f.max !== undefined) rs.push({ type: 'number', max: Number(f.max), message: '不能大于 ' + f.max, trigger: 'blur' })
    }
    if (rs.length) out[f.key] = rs
  }
  rulesCache[key] = out
  return out
}
function setFormRef(c, el) {
  if (el) formRefs[cardKey(c)] = el
}

function initForm(c) {
  const s = st(c)
  for (const f of c.fields || []) {
    if (s.form[f.key] === undefined) s.form[f.key] = f.default !== undefined ? f.default : undefined
  }
  // default_from：表单先 load 一份数据，再把当前值填进来（如主机名、当前时间戳）。
  // 只应用一次——刷新推送每次都覆盖会把用户正在改的输入框打回去。
  if (c.default_from && s.data && !s.defaultsApplied) {
    s.defaultsApplied = true
    for (const k of Object.keys(c.default_from)) {
      const v = vget(s.data, c.default_from[k])
      if (v !== '' && v !== null && v !== undefined) s.form[k] = v
    }
  }
}

// 本组件已经建立的订阅：切插件/卸载时按这份清单退订
const subscribedKeys = new Set()
function syncSubs(cards) {
  if (!useBus()) return
  const keep = new Set()
  for (const c of cards || []) {
    if (c.load) keep.add(subKey(c))
    if (c.result_refresh_ms) keep.add(subKey(c) + '#result')
    if (c.type === 'chart') keep.add(subKey(c) + '#chart')
  }
  const b = busOf()
  for (const k of [...subscribedKeys]) {
    if (keep.has(k)) continue
    b.unsubscribe(k)
    subscribedKeys.delete(k)
  }
}
function reloadCard(c) {
  loadCard(c, null, true)
}
// 头部「刷新」：目录扫描必须带 force，否则拿到的还是上一份快照
function onRefresh(c) {
  if (c.type === 'tree' && !st(c).started) return
  if (c.type === 'tree') treeRescan(c)
  else if (c.type === 'chart') {
    loadChartData(c, true).then(() => subscribeChart(c, true))
  }
  else reloadCard(c)
}
function clock(ts) {
  const n = Number(ts) || 0
  if (!n) return ''
  return new Date(n).toLocaleTimeString()
}
// 页面切到后台就停掉服务端采集，回来再按最新参数订阅一次
function onVisibility() {
  if (!useBus()) return
  if (document.hidden) busOf().pauseAll()
  else busOf().resumeAll()
}

// 昂贵卡片（目录扫描）只先取筛选项，等用户点「开始扫描」再真正执行
async function loadOptions(c) {
  if (!c.options_load) return
  const s = st(c)
  try {
    const r = await call(c.options_load, {})
    if (r && r.ok === true) {
      s.options = r.data || {}
      initFilter(c)
    }
  } catch (e) {
    // 选项拉不到就让用户手填/稍后重试，不阻塞卡片
  }
}

// 管理台：把「取数」变成订阅。服务端按 (plugin, op, params) 合并采集并推回来，
// 页面不再为每张卡片各挂一个定时器；首次进入仍显示骨架，后续推送静默更新。
function subscribeCard(c, extra, force) {
  const s = st(c)
  // 静态 options 的筛选（连接范围：仅监听/全部）在订阅前就要定下来，
  // 否则第一次订阅不带 listen，界面显示的是「全部」而标签写「仅监听」
  initFilter(c)
  const params = cardParams(c, extra)
  const every = Number(c.refresh_ms) || 0
  const spec = JSON.stringify([props.pluginId, c.load, params, every])
  // 翻页/排序/筛选换了参数也要给个加载态，否则点了表头像没反应；
  // 但不清空现有数据，表格保持可见
  if (!s.data || s.lastSpec !== spec) s.loading = true
  s.lastSpec = spec
  s.err = ''
  const b = busOf()
  const key = subKey(c)
  b.subscribe(key, { plugin: props.pluginId, op: c.load, params, every }, (m) => applyPush(c, m))
  subscribedKeys.add(key)
  if (force) b.trigger(key)
  // WS 被反向代理挡住时不能让卡片一直空着：几秒还没连上就退回 HTTP 取一次
  clearTimeout(s.wd)
  s.wd = setTimeout(() => {
    if (s.loading && !s.data && !b.isReady()) httpLoad(c, extra)
  }, 4000)
}

// 推送合并：内容没变（same）只更新时间戳，不重建表格；失败保留上一份数据，
// 避免设备抖一下就整块清空——这是旧轮询最影响操作的地方。
function applyPush(c, m) {
  if (!m) return
  const s = st(c)
  if (m.t === 'conn') {
    s.link = m.up ? 'up' : 'down'
    return
  }
  s.ts = m.ts || 0
  clearTimeout(s.wd)
  if (m.same) {
    s.loading = false
    return
  }
  if (m.ok !== true) {
    s.err = m.error || '加载失败'
    s.loading = false
    return
  }
  s.err = ''
  s.data = m.data || {}
  s.started = true
  s.loading = false
  initForm(c)
  syncSelection(c)
  // 首次拿到选项后自动选中默认项，再按该项取一次数据（第二次不会再次触发）
  if (initFilter(c)) {
    subscribeCard(c)
    return
  }
  fillDefaults(c)
}

// 首屏表单没有默认值时，把常用的第一个选项填上（避免「必填但空着」的死路）
function fillDefaults(c) {
  const s = st(c)
  for (const f of c.fields || []) {
    if (f.required && f.type === 'select' && !s.form[f.key] && f.default === undefined) {
      const opts = optionsOf(c, f)
      // 只有一个可选项时自动带上；列表很长时由插件声明 auto_first 才取第一项，
      // 避免用户没看就提交到错误的目标（如服务/网卡）。
      if (opts.length === 1 || (f.auto_first && opts.length)) s.form[f.key] = opts[0].value
    }
  }
}

async function loadCard(c, extra, force) {
  if (!c.load || !props.available) return
  if (c.requires_sel && !selection.row) {
    const s0 = st(c)
    s0.data = null
    s0.loading = false
    s0.err = ''
    return
  }
  if (useBus()) {
    subscribeCard(c, extra, force)
    return
  }
  await httpLoad(c, extra)
}

// 没有数据通道时的老路径（设备本地页）：HTTP 拉取 + 页面定时刷新
async function httpLoad(c, extra) {
  const s = st(c)
  s.loading = true
  s.err = ''
  const params = cardParams(c, extra)
  const sig = props.pluginId + '|' + c.load + '|' + JSON.stringify(params)
  try {
    // 同一轮里两张卡片用同一个 op/参数（如 core 配置 + 转储文件）只发一次请求
    let prom = inflight.get(sig)
    if (!prom) {
      prom = call(c.load, params)
      inflight.set(sig, prom)
      prom.then(() => inflight.delete(sig), () => inflight.delete(sig))
    }
    const r = await prom
    if (!r || r.ok !== true) {
      s.err = (r && r.error) || '加载失败'
      s.data = null
      return
    }
    const data = r.data || {}
    // 本地页没有服务端去重（管理台走 WS 时由服务端发 same）：这里比一次内容，
    // 没变化就只更新时间，不重设 s.data —— 否则每 5 秒整张表重建，滚动位置和
    // 鼠标悬停都会被打断，看起来就是「刷新时卡一下」。
    const sig2 = JSON.stringify(data)
    s.ts = Date.now()
    if (s.sig === sig2) {
      s.loading = false
      return
    }
    s.sig = sig2
    s.data = data
    s.started = true
    armRefresh(c)
    initForm(c)
    syncSelection(c)
    // 首次拿到选项后自动选中默认项，再按该项取一次数据（第二次不会再次触发）
    if (initFilter(c)) {
      s.loading = false
      await loadCard(c)
      return
    }
    fillDefaults(c)
  } catch (e) {
    s.err = e.message || String(e)
  } finally {
    s.loading = false
  }
}

// ------------------------------------------------------------ 表格键盘
// 行操作类表格的键盘路径：↑↓ 选行、Enter 跑第一个可用动作、Shift+F10 打开动作菜单、
// Esc 退出。鼠标操作保持不变，键盘只是等价入口，不是另一套逻辑。
function setTableWrap(c, el) {
  if (el) tableWraps[cardKey(c)] = el
}
function setKbMenu(c, el) {
  if (el) kbMenus[cardKey(c)] = el
}
function rowClass(c, i) {
  const s = st(c)
  return s.kbFocus && s.kbIndex === i ? 'plg-kb-on' : ''
}
function tableRowClass(c, row, rowIndex) {
  const cls = []
  if (st(c).kbFocus && st(c).kbIndex === rowIndex) cls.push('plg-kb-on')
  if (isSelectedRow(c, row)) cls.push('plg-row-sel')
  return cls.join(' ')
}
function onTableFocus(c) {
  st(c).kbFocus = true
}
function onTableBlur(c, e) {
  const s = st(c)
  // 焦点进入动作菜单（弹层被 teleport 到 body）不算离开表格，否则菜单刚打开就关
  const menu = kbMenus[cardKey(c)]
  if (e && e.relatedTarget && menu && menu.contains(e.relatedTarget)) return
  s.kbFocus = false
  s.kbMenu = false
}
function closeKbMenu(c) {
  st(c).kbMenu = false
  focusTable(c)
}
// 焦点在输入框/按钮/下拉里时，方向键与回车归控件自己，表格不再抢键
function isFormish(el) {
  return !!(el && el.closest && el.closest('input,textarea,select,button,a,label,.el-select,.el-dropdown,.el-pagination,.el-radio-group,.el-checkbox'))
}
function kbActions(c) {
  const row = pageRows(c)[st(c).kbIndex]
  if (!row) return []
  return visibleActions(c, row).filter((a) => opAllowed(c, a))
}
function scrollRow(c, i) {
  const wrap = tableWraps[cardKey(c)]
  if (!wrap) return
  const tr = wrap.querySelectorAll('.el-table__body tbody tr')[i]
  if (tr && tr.scrollIntoView) tr.scrollIntoView({ block: 'nearest' })
}
function onTableKey(c, e) {
  if (isFormish(e.target)) return
  const s = st(c)
  const rows = pageRows(c)
  if (!rows.length) return
  if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    e.preventDefault()
    const step = e.key === 'ArrowDown' ? 1 : -1
    s.kbIndex = Math.max(0, Math.min(rows.length - 1, (s.kbIndex || 0) + step))
    s.kbMenu = false
    scrollRow(c, s.kbIndex)
  }
  else if (e.key === 'Enter') {
    const a = kbActions(c)[0]
    if (!a) return
    e.preventDefault()
    runAction(c, a, rows[s.kbIndex], { keyboard: true })
  }
  else if (e.key === 'F10' && e.shiftKey) {
    e.preventDefault()
    s.kbMenu = true
    nextTick(() => {
      const menu = kbMenus[cardKey(c)]
      const btn = menu && menu.querySelector('.plg-kb-item')
      if (btn) btn.focus()
    })
  }
  else if (e.key === 'Escape') {
    if (s.kbMenu) {
      s.kbMenu = false
      e.stopPropagation()
    }
    else s.kbFocus = false
  }
}
function runKbAction(c, a) {
  st(c).kbMenu = false
  runAction(c, a, pageRows(c)[st(c).kbIndex], { keyboard: true })
}
function focusTable(c) {
  const wrap = tableWraps[cardKey(c)]
  if (wrap) wrap.focus()
}

// ------------------------------------------------------------ 动作回执
// 成功也留一条：用户切走再回来能确认「刚才那下生效了」；失败带原参数，可直接重试。
function actionTarget(c, a, row) {
  if (a.target) return fillText(a.target, row, st(c).form)
  if (!row) return ''
  const col = (c.columns || []).find((x) => x && x.key && x.key !== '__fill')
  if (!col) return ''
  const v = row[col.key]
  return v === undefined || v === null ? '' : String(v)
}
function setReceipt(c, ok, text, retry) {
  st(c).receipt = { ok, text, retry: retry || null, at: Date.now() }
}
function retryReceipt(c) {
  const r = st(c).receipt && st(c).receipt.retry
  if (!r) return
  if (r.kind === 'action') runAction(c, r.a, r.row)
  else if (r.kind === 'console') runConsole(c, r.preset, false)
  else if (r.kind === 'rollback') doRollbackOp(c, r.which)
  else submitParams(c, r.params, r.confirm)
}

async function runAction(c, a, row, opts) {
  const s = st(c)
  const kb = !!(opts && opts.keyboard)
  if (a.confirm) {
    try {
      await ElMessageBox.confirm(fillText(a.confirm, row, s.form), a.label || '确认操作', { type: 'warning' })
    } catch (e) {
      if (kb) focusTable(c)
      return
    }
  }
  s.saving = true
  s.err = ''
  const target = actionTarget(c, a, row)
  try {
    const r = await call(a.op, resolve(a.params, row, s.form), a.plugin, a.write)
    if (!r || r.ok !== true) {
      const msg = (r && r.error) || '操作失败'
      // 回执里已经有「动作 + 原因 + 重试」，卡片顶部不再重复一条 alert
      setReceipt(c, false, (a.label || '操作') + '失败：' + msg, { kind: 'action', a, row })
      ElMessage.error(msg)
      return
    }
    ElMessage.success(a.success || '已完成')
    setReceipt(c, true, [a.success || (a.label + '完成'), target].filter(Boolean).join(' · '))
    if (c.load) await loadCard(c, null, true)
  } catch (e) {
    const msg = e.message || String(e)
    setReceipt(c, false, (a.label || '操作') + '失败：' + msg, { kind: 'action', a, row })
    ElMessage.error(msg)
  } finally {
    s.saving = false
    if (kb) focusTable(c)
  }
}

async function submitForm(c) {
  const s = st(c)
  const ref = formRefs[cardKey(c)]
  if (ref) {
    const ok = await ref.validate().then(() => true).catch(() => false)
    if (!ok) return
  }
  const params = {}
  for (const f of visibleFields(c)) {
    if (s.form[f.key] !== undefined && (s.form[f.key] !== '' || f.send_empty === true)) params[f.key] = s.form[f.key]
  }
  Object.assign(params, resolve(c.params, null, s.form))
  await submitParams(c, params, c.confirm)
}

async function submitParams(c, params, confirm) {
  const s = st(c)
  if (confirm) {
    try {
      await ElMessageBox.confirm(fillText(confirm, null, s.form), c.submit_text || '确认提交', { type: 'warning' })
    } catch (e) {
      return
    }
  }
  s.saving = true
  s.err = ''
  // 提交前回报「AI 填的值被改成了什么」，只在填过建议的表单上生效
  noteAssistSubmit(c.ai_form, s.form)
  try {
    const r = await call(c.submit, params, c.submit_plugin, c.write === true)
    if (!r || r.ok !== true) {
      const msg = (r && r.error) || '提交失败'
      setReceipt(c, false, (c.submit_text || '提交') + '失败：' + msg, { kind: 'submit', params, confirm })
      ElMessage.error(msg)
      return
    }
    ElMessage.success(c.success || '已保存')
    setReceipt(c, true, c.success || (c.submit_text || '提交') + '完成')
    if (formDlg.card === c && !c.show_result) formDlg.open = false
    if (c.rollback) startRollback(c, params, r.data || {})
    if (c.show_result) {
      s.page = 1
      st(c).result = r.data || {}
      s.resultParams = params
      s.resultPaused = false
      armResult(c, params)
    }
    for (const card of props.cards) {
      if (card !== c) loadCard(card, null, true)
    }
  } catch (e) {
    const msg = e.message || String(e)
    setReceipt(c, false, (c.submit_text || '提交') + '失败：' + msg, { kind: 'submit', params, confirm })
    ElMessage.error(msg)
  } finally {
    s.saving = false
  }
}

// 表格/文本卡片的轮询：服务状态这类数据要“活着”，靠卡片自己声明间隔，
// 页面不用为每个插件写一套定时器。
function armRefresh(c) {
  // 管理台的节奏由数据通道控制（订阅自带间隔，服务端合并），这里只服务本地页
  if (useBus()) return
  const key = cardKey(c)
  if (!c.refresh_ms || !c.load || refreshTimers.has(key)) return
  if (c.lazy && !st(c).started) return
  const t = setInterval(() => {
    if (document.hidden || st(c).loading) return
    loadCard(c)
  }, Math.max(1000, Number(c.refresh_ms) || 3000))
  refreshTimers.set(key, t)
}

function stopTimer(map, key) {
  const t = map.get(key)
  if (t) {
    clearInterval(t)
    map.delete(key)
  }
}

function stopResult(c) {
  stopTimer(resultTimers, cardKey(c))
  const rk = subKey(c) + '#result'
  if (useBus() && subscribedKeys.has(rk)) {
    busOf().unsubscribe(rk)
    subscribedKeys.delete(rk)
  }
}
// 暂停 = 退订：设备端不再为这张卡采集，输出留在当前画面；继续时重新订阅补一份最新的
function toggleResultPause(c) {
  const s = st(c)
  s.resultPaused = !s.resultPaused
  if (s.resultPaused) stopResult(c)
  else if (s.resultParams) armResult(c, s.resultParams)
}

// 表单结果跟随：日志/诊断这类输出可以边看边更新，重跑时只更新结果、不弹提示
// 结果轮询：默认 re-call submit（日志、诊断这类幂等读取）；
// 长任务用 result_op + result_job_key 换成「提交一次、之后只查作业」。
function resultParams(c, params) {
  const out = Object.assign({}, params || {})
  const jk = c.result_job_key
  const job = jk && st(c).result ? st(c).result[jk] : undefined
  if (jk && job !== undefined && job !== null && job !== '') out[jk] = job
  return out
}
function armResult(c, params) {
  stopResult(c)
  if (c.result_table && c.result_table.known) refreshKnownHosts()
  if (!c.result_refresh_ms || !c.show_result) return
  const op = c.result_op || c.submit
  const q = resultParams(c, params)
  if (useBus()) {
    const key = subKey(c) + '#result'
    busOf().subscribe(key, {
      plugin: props.pluginId, op, params: q, every: Number(c.result_refresh_ms) || 0,
    }, (m) => {
      if (!m || m.t === 'conn' || m.ok !== true || m.same) return
      if (st(c).resultPaused) return
      st(c).result = m.data || {}
      // 作业结束就退订，别让设备继续被轮询
      if (resultFinished(c)) stopResult(c)
    })
    subscribedKeys.add(key)
    return
  }
  const key = cardKey(c)
  const t = setInterval(async () => {
    if (document.hidden || st(c).saving || st(c).resultPaused) return
    try {
      const r = await call(op, q)
      if (r && r.ok === true) {
        st(c).result = r.data || {}
        if (resultFinished(c)) stopResult(c)
      }
    } catch (e) {
      // 跟随失败不打断：保留上一次输出，用户可手动点「查看」
    }
  }, Math.max(1000, Number(c.result_refresh_ms) || 2000))
  resultTimers.set(key, t)
}

// ------------------------------------------------------------ 流式通道
// 卡片声明 stream.op 后由 relay 的 /ws/plugin/<devid>/<plugin>/<op> 打开；
// 参数 = params + 筛选值 + 表单字段，和普通卡片取值规则一致。
function streamParams(c) {
  const out = Object.assign({}, c.params || {})
  if (c.filter && st(c).filter !== '' && st(c).filter !== undefined) out[c.filter.key] = st(c).filter
  for (const f of c.fields || []) {
    const v = st(c).form[f.key]
    if (v !== undefined && v !== null && v !== '') out[f.key] = v
  }
  return out
}
function streamUrl(c, params) {
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://'
  const q = new URLSearchParams({ params: JSON.stringify(params) })
  // 只读模式不申请写权限：没有 plugin.write 的账号也能看串口输出
  const roField = (c.fields || []).find((f) => f.key === 'readonly')
  const roWhen = c.stream.readonly_when
  const readonly = !!(roField && st(c).form[roField.key]) ||
    !!(roWhen && String(st(c).form[roWhen.field]) === String(roWhen.equals))
  if (c.stream.write && !readonly) q.set('write', '1')
  const url = proto + location.host + '/ws/plugin/' + encodeURIComponent(props.devid) + '/' +
    encodeURIComponent(props.pluginId) + '/' + encodeURIComponent(c.stream.op) + '?' + q.toString()
  return props.isLocal ? withLocalToken(url) : url
}
function setStreamRef(c, el) {
  if (el) streamRefs[cardKey(c)] = el
}
function scrollStream(c) {
  const el = streamRefs[cardKey(c)]
  if (el) el.scrollTop = el.scrollHeight
}
function streamText(c) {
  const s = st(c).stream
  if (!s.hex) return s.buf
  if (!s.raw.length) return ''
  const total = s.raw.reduce((n, x) => n + x.length, 0)
  const all = new Uint8Array(total)
  let off = 0
  for (const x of s.raw) { all.set(x, off); off += x.length }
  return hexDump(all)
}
function clearStream(c) {
  const s = st(c).stream
  s.buf = ''
  s.raw = []
  s.rawLen = 0
}
function b64Of(text) {
  const bytes = new TextEncoder().encode(text)
  let s = ''
  for (const b of bytes) s += String.fromCharCode(b)
  return btoa(s)
}
function closeStream(c) {
  const key = cardKey(c)
  const ws = streamSockets.get(key)
  if (ws) {
    try { ws.close() } catch (e) { /* 已经断开 */ }
    streamSockets.delete(key)
  }
  const s = st(c).stream
  s.on = false
  s.connecting = false
}
function openStream(c) {
  const s = st(c).stream
  s.err = ''
  s.buf = ''
  if (props.transport?.writePerm) {
    s.err = '当前宿主不支持此插件的流式通道'
    return
  }
  if (props.isLocal) {
    // 设备本地页没有插件流通道（agent 内嵌页只暴露 HTTP/插件调用）
    s.err = '本地页不支持流式通道，请在管理台打开'
    return
  }
  if (c.filter && (st(c).filter === '' || st(c).filter === undefined || st(c).filter === null)) {
    s.err = '请先选择' + (c.filter.placeholder || '目标')
    return
  }
  closeStream(c)
  s.connecting = true
  let ws
  try {
    ws = new WebSocket(streamUrl(c, streamParams(c)))
    ws.binaryType = 'arraybuffer'
  } catch (e) {
    s.connecting = false
    s.err = '无法建立连接：' + (e.message || e)
    return
  }
  streamSockets.set(cardKey(c), ws)
  ws.onopen = () => {
    s.connecting = false
    s.on = true
  }
  ws.onmessage = (ev) => {
    let text
    let bytes = null
    if (typeof ev.data === 'string') {
      text = ev.data
      bytes = new TextEncoder().encode(ev.data)
    } else {
      bytes = new Uint8Array(ev.data)
      text = new TextDecoder('utf-8', { fatal: false }).decode(bytes)
    }
    // 控制帧：open_ok / error；其余都按设备输出处理
    if (text[0] === '{' && text.indexOf('"op"') > 0 && text.length < 4096) {
      try {
        const j = JSON.parse(text)
        if (j.op === 'open_ok') { s.ro = !!j.readonly; return }
        if (j.op === 'error') { s.err = j.msg || '打开失败'; return }
      } catch (e) { /* 不是 JSON，按普通输出显示 */ }
    }
    s.buf += text
    s.raw.push(bytes)
    s.rawLen += bytes.length
    // 只留最近 150KB：串口刷屏时页面不能跟着涨内存
    while (s.rawLen > 160000 && s.raw.length > 1) {
      s.rawLen -= s.raw[0].length
      s.raw.shift()
    }
    if (s.buf.length > 200000) s.buf = s.buf.slice(-150000)
    scrollStream(c)
  }
  ws.onerror = () => {
    s.err = s.err || '连接失败'
    s.connecting = false
  }
  ws.onclose = () => {
    s.on = false
    s.connecting = false
    streamSockets.delete(cardKey(c))
  }
}
async function toggleStream(c) {
  if (st(c).stream.on || st(c).stream.connecting) {
    closeStream(c)
    return
  }
  // 破坏现场的操作（强制接管）连接前确认；按条件仅在该模式下弹框
  const sq = c.stream || {}
  const cw = sq.confirm_when
  const needConfirm = sq.confirm || (cw && String(st(c).form[cw.field]) === String(cw.equals))
  if (needConfirm) {
    const text = sq.confirm || cw.text || '确定连接？'
    try {
      await ElMessageBox.confirm(fillText(text, null, st(c).form), c.title || '确认', { type: 'warning' })
    } catch (e) {
      return
    }
  }
  openStream(c)
}
function sendStream(c) {
  const s = st(c).stream
  const ws = streamSockets.get(cardKey(c))
  if (!ws || !s.on || s.ro) return
  const data = s.input
  if (!data) return
  s.input = ''
  const eol = st(c).form.crlf ? '\r\n' : (c.send_cr === false ? '' : '\r')
  ws.send(JSON.stringify({ op: 'write', data: b64Of(data + eol) }))
}

// ------------------------------------------------------------ 图表卡片
// 曲线：配置与元数据走 config_op，历史/增量走 points_op + 共享点位缓存，
// 实时更新用数据通道订阅 latest_op（本地页退回定时 HTTP）。
function chartSt(c) { return st(c).chart }
function chartEnabled(c) {
  return ((chartSt(c).cfg && chartSt(c).cfg.items) || []).filter((x) => x.enabled !== false)
}
function chartGroups(c) {
  return (chartSt(c).cfg && chartSt(c).cfg.groups) || []
}
function chartGroupOf(c, name) {
  const all = (chartSt(c).cfg && chartSt(c).cfg.items) || []
  const it = all.find((x) => x.series === name)
  if (it && it.group) return it.group
  if (name === 'cpu' || name === 'mem') return 'percent'
  if (name === 'load') return 'load'
  if (name === 'temp') return 'temp'
  if (String(name).startsWith('proc:')) return String(name).endsWith(':mem') ? 'proc-mem' : 'proc-cpu'
  return 'rate'
}
function chartActiveGroups(c) {
  const cs = chartSt(c)
  return chartGroups(c).filter((g) => cs.selected.some((name) => chartGroupOf(c, name) === g.key))
}
function chartGroupHasPoints(c, key) {
  return chartSt(c).selected.some((name) => chartGroupOf(c, name) === key &&
    seriesPoints(props.devid, name).length > 0)
}
function chartItemLabel(c, series) {
  const cs = chartSt(c)
  const it = chartEnabled(c).find((x) => x.series === series)
  const m = /^proc:(\d+):(cpu|mem)$/.exec(String(series))
  if (m && cs.procNames[m[1]]) {
    return cs.procNames[m[1]] + '[' + m[1] + ']' + (m[2] === 'cpu' ? ' CPU' : ' 内存')
  }
  return (it && it.label) || series
}
function chartStorageKey(c) {
  return (c.storage_key || 'rtunnel.metrics.selected') + '.' + (props.devid || 'local')
}
function saveChartSelection(c) {
  try { localStorage.setItem(chartStorageKey(c), JSON.stringify(chartSt(c).selected || [])) } catch (e) { /* ignore */ }
}
function loadChartLib() {
  if (ChartCtor) return Promise.resolve(ChartCtor)
  if (!chartLoading) {
    chartLoading = import('chart.js/auto')
      .then((m) => (ChartCtor = m.default))
      .catch(() => { chartLoading = null; return null })
  }
  return chartLoading
}
function chartPalette() {
  return [
    cssColor('--chart-cpu', '#4a9eff'),
    cssColor('--chart-mem', '#f5a623'),
    cssColor('--chart-ok', '#57ab5a'),
    cssColor('--chart-alt', '#b083f0'),
    cssColor('--chart-danger', '#e5534b'),
  ]
}
function setChartCanvas(c, group, el) {
  const k = cardKey(c) + ':' + group
  if (el) chartCanvas[k] = el
  else delete chartCanvas[k]
}
function destroyCardCharts(c) {
  const prefix = cardKey(c) + ':'
  for (const [k, inst] of [...chartInstances]) {
    if (!k.startsWith(prefix)) continue
    try { inst.destroy() } catch (e) { /* 已销毁 */ }
    chartInstances.delete(k)
  }
  chartSeqs.delete(cardKey(c))
}
function destroyAllCharts() {
  for (const [, inst] of chartInstances) {
    try { inst.destroy() } catch (e) { /* 已销毁 */ }
  }
  chartInstances.clear()
  chartSeqs.clear()
  for (const k of Object.keys(chartCanvas)) delete chartCanvas[k]
}
function syncChartProcNames(c) {
  const cs = chartSt(c)
  for (const name of cs.selected) {
    const m = /^proc:(\d+):(cpu|mem)$/.exec(String(name))
    if (!m) continue
    const pts = seriesPoints(props.devid, name)
    for (let i = pts.length - 1; i >= 0; i--) {
      if (pts[i] && pts[i].name) { cs.procNames[m[1]] = String(pts[i].name); break }
    }
  }
}
async function initChart(c) {
  const cs = chartSt(c)
  if (!props.available) return
  cs.loading = true
  cs.err = ''
  try {
    const r = await call(c.config_op || 'series_config', {})
    if (!r || r.ok !== true) {
      cs.err = (r && r.error) || '加载失败'
      cs.loading = false
      return
    }
    cs.cfg = r.data || {}
    const enabled = chartEnabled(c).map((x) => x.series)
    let saved = null
    try { saved = JSON.parse(localStorage.getItem(chartStorageKey(c)) || 'null') } catch (e) { saved = null }
    let sel = Array.isArray(saved) ? saved.filter((x) => enabled.includes(x)) : []
    if (!sel.length) {
      const prefer = enabled.filter((s) => s === 'cpu' || s === 'mem' || String(s).startsWith('proc:'))
      sel = prefer.length ? prefer : enabled.slice(0, 1)
    }
    cs.selected = [...new Set(sel)]
    cs.loaded = true
    cs.loading = false
    await loadChartData(c, false)
    subscribeChart(c, true)
  } catch (e) {
    cs.err = e.message || String(e)
    cs.loading = false
  }
}
function subscribeChart(c, force) {
  const cs = chartSt(c)
  const key = subKey(c) + '#chart'
  if (useBus()) {
    const b = busOf()
    const params = { series: (cs.selected || []).slice() }
    const every = Number(c.refresh_ms) || 0
    b.subscribe(key, { plugin: props.pluginId, op: c.latest_op || 'series_latest', params, every },
      (m) => applyChartPush(c, m))
    subscribedKeys.add(key)
    if (force) b.trigger(key)
  } else {
    stopTimer(refreshTimers, key)
    const every = Math.max(1000, Number(c.refresh_ms) || 2000)
    const t = setInterval(() => {
      if (document.hidden || !cs.selected.length) return
      pollChartLatest(c)
    }, every)
    refreshTimers.set(key, t)
  }
}
function stopChartSubscription(c) {
  const key = subKey(c) + '#chart'
  stopTimer(refreshTimers, key)
  if (useBus() && subscribedKeys.has(key)) {
    busOf().unsubscribe(key)
    subscribedKeys.delete(key)
  }
}
async function pollChartLatest(c) {
  const cs = chartSt(c)
  if (!cs.selected.length) return
  try {
    const r = await call(c.latest_op || 'series_latest', { series: cs.selected.slice() })
    if (r && r.ok === true) applyChartData(c, r.data || {})
  } catch (e) { /* 离线时保留当前曲线 */ }
}
function applyChartPush(c, m) {
  if (!m || m.t === 'conn') return
  if (m.same) return
  if (m.ok !== true) {
    chartSt(c).err = m.error || '加载失败'
    return
  }
  chartSt(c).err = ''
  applyChartData(c, m.data || {})
}
function applyChartData(c, data) {
  const cs = chartSt(c)
  let changed = false
  for (const it of data.items || []) {
    if (!it || !it.series || !it.point) continue
    const m = /^proc:(\d+):(cpu|mem)$/.exec(String(it.series))
    if (m && it.point.name) cs.procNames[m[1]] = String(it.point.name)
    if (pushSeriesPoint(props.devid, it.series, it.point)) changed = true
  }
  if (changed) renderCharts(c)
}
async function loadChartData(c, full) {
  const cs = chartSt(c)
  const s = st(c)
  if (!cs.selected.length) {
    destroyCardCharts(c)
    return
  }
  cs.loading = true
  s.loading = true
  try {
    await pullSeriesPoints(props.devid, cs.selected.slice(), full)
    syncChartProcNames(c)
  } catch (e) {
    cs.err = e.message || String(e)
  } finally {
    cs.loading = false
    s.loading = false
  }
  await nextTick()
  renderCharts(c)
}
async function onChartPick(c) {
  saveChartSelection(c)
  if (!chartSt(c).selected.length) {
    stopChartSubscription(c)
    destroyCardCharts(c)
    return
  }
  await loadChartData(c, false)
  subscribeChart(c, true)
}
async function onChartAll(c) {
  const cs = chartSt(c)
  cs.selected = chartEnabled(c).map((x) => x.series)
  saveChartSelection(c)
  await loadChartData(c, false)
  subscribeChart(c, true)
}
function onChartClear(c) {
  chartSt(c).selected = []
  saveChartSelection(c)
  stopChartSubscription(c)
  destroyCardCharts(c)
}
async function renderCharts(c) {
  const key = cardKey(c)
  const cs = chartSt(c)
  const active = chartActiveGroups(c)
  const alive = new Set(active.map((g) => key + ':' + g.key))
  for (const [k, inst] of [...chartInstances]) {
    if (!k.startsWith(key + ':') || alive.has(k)) continue
    try { inst.destroy() } catch (e) { /* 已销毁 */ }
    chartInstances.delete(k)
  }
  if (!active.length) return
  const seq = (chartSeqs.get(key) || 0) + 1
  chartSeqs.set(key, seq)
  const Chart = await loadChartLib()
  if (!Chart || chartSeqs.get(key) !== seq) return
  const colors = chartPalette()
  for (const g of active) {
    const pk = key + ':' + g.key
    const el = chartCanvas[pk]
    if (!el) continue
    const old = chartInstances.get(pk)
    if (old) {
      try { old.destroy() } catch (e) { /* 已销毁 */ }
      chartInstances.delete(pk)
    }
    const names = cs.selected.filter((name) => chartGroupOf(c, name) === g.key)
    const built = buildChartData({
      groupKey: g.key,
      names,
      pointsOf: (name) => seriesPoints(props.devid, name),
      labelOf: (name) => chartItemLabel(c, name),
      colors,
    })
    if (!built) continue
    chartInstances.set(pk, new Chart(el.getContext('2d'), {
      type: 'line',
      data: { labels: formatChartLabels(built.timestamps), datasets: built.datasets },
      options: lineChartOptions(),
    }))
  }
}
function onChartTheme() {
  for (const c of props.cards || []) {
    if (c.type === 'chart') renderCharts(c)
  }
}

onMounted(() => {
  props.cards.forEach((c) => {
    initForm(c)
    initMeta(c)
    if (c.result_table && c.result_table.known) refreshKnownHosts()
    if (c.options_load) loadOptions(c)
    if (c.type === 'harness_chat') initChat(c)
    if (c.type === 'chart') initChart(c)
    else if (!c.lazy) loadCard(c)
    armRefresh(c)
  })
  document.addEventListener('visibilitychange', onVisibility)
  window.addEventListener('rt-theme', onChartTheme)
})
function closeAllStreams() {
  streamSockets.forEach((ws) => {
    try { ws.close() } catch (e) { /* 已经断开 */ }
  })
  streamSockets.clear()
}
watch(() => props.cards, (v) => {
  refreshTimers.forEach((t) => clearInterval(t))
  refreshTimers.clear()
  resultTimers.forEach((t) => clearInterval(t))
  resultTimers.clear()
  closeAllStreams()
  destroyAllCharts()
  rollbackTimers.forEach((t) => clearInterval(t))
  rollbackTimers.clear()
  syncSubs(v)
  ;(v || []).forEach((c) => {
    initForm(c)
    initMeta(c)
    if (c.options_load) loadOptions(c)
    if (c.type === 'harness_chat') initChat(c)
    if (c.type === 'chart') initChart(c)
    else if (!c.lazy) loadCard(c)
    armRefresh(c)
  })
})
watch(() => props.pluginId, () => {
  // 同一个卡片 id 在另一个插件里含义不同（如 info），不能沿用旧数据/校验规则
  refreshTimers.forEach((t) => clearInterval(t))
  refreshTimers.clear()
  destroyAllCharts()
  for (const k of Object.keys(state)) delete state[k]
  for (const k of Object.keys(rulesCache)) delete rulesCache[k]
  loadedSeen.clear()
  syncSubs([])
})
watch(() => props.available, (on) => {
  if (on) {
    props.cards.forEach((c) => {
      if (c.type === 'harness_chat') initChat(c)
      if (c.type === 'chart') initChart(c)
      else loadCard(c)
    })
  } else if (useBus()) {
    syncSubs([])
  }
})
onBeforeUnmount(() => {
  refreshTimers.forEach((t) => clearInterval(t))
  refreshTimers.clear()
  resultTimers.forEach((t) => clearInterval(t))
  resultTimers.clear()
  closeAllStreams()
  destroyAllCharts()
  rollbackTimers.forEach((t) => clearInterval(t))
  rollbackTimers.clear()
  document.removeEventListener('visibilitychange', onVisibility)
  window.removeEventListener('rt-theme', onChartTheme)
  if (useBus()) {
    const b = busOf()
    for (const k of subscribedKeys) b.unsubscribe(k)
    subscribedKeys.clear()
    // 还有别的卡片/页面在用这条连接就留着，否则断开省掉空连接
    if (!b.hasSubs()) closePluginBus(props.devid)
  }
})
</script>

<style scoped>
.plg-cards { display: flex; flex-direction: column; gap: 12px; }
/* 宽屏两列：表格类占整行，键值/表单并排，网络快照那种一屏 8 张表的页面短一半多 */
@media (min-width: 1280px) {
  .plg-cards { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 14px; align-items: start; }
  .plg-cards > .plg-span-2 { grid-column: span 2; }
}
.plg-card { min-width: 0; }
/* 页签卡片：不套外层卡片；标题行 + el-tabs，内层卡片沿用同一套网格 */
.plg-tabs-wrap { min-width: 0; display: flex; flex-direction: column; gap: 8px; }
.plg-tabs-head { display: flex; align-items: baseline; gap: 8px; flex-wrap: wrap; }
.plg-tabs-head .plg-sub { white-space: normal; flex: 1 1 auto; }
.plg-tabs :deep(.el-tabs__header) { margin-bottom: 10px; }
.plg-tabs-cards { padding-top: 2px; }
.plg-card :deep(.el-card__header) { padding: 12px 14px 0; border-bottom: 0; }
.plg-card :deep(.el-card__body) { padding: 0 14px 12px; }
.plg-card-h { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; flex-wrap: wrap; }
.plg-card-body { min-height: 32px; }
.plg-card-t { font-weight: 600; white-space: nowrap; }
.plg-sub { color: var(--el-text-color-secondary); font-size: 12px; min-width: 0; flex: 1 1 auto; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.spacer { flex: 1; }
.plg-table { width: 100%; }
/* 窄屏时列宽不够会顶出卡片：允许在卡片内横向滚动，而不是被裁掉 */
.plg-table-wrap { width: 100%; overflow-x: auto; -webkit-overflow-scrolling: touch; position: relative; }
/* 字段 + ✦ 同一行：输入框占满剩余宽度，按钮不换行 */
.plg-field-row { display: flex; align-items: center; gap: 6px; width: 100%; }
.plg-field-row > .plg-field, .plg-field-row > .plg-num { flex: 1 1 auto; min-width: 0; }
.plg-field-row :deep(.ai-dot) { flex: 0 0 auto; }
/* 标注名在主列，原名缩小放后面；备注另起一行灰字 */
.plg-meta-cell { display: flex; flex-direction: column; gap: 1px; line-height: 1.35; }
.plg-meta-raw { color: var(--el-text-color-placeholder); font-size: 11px; }
.plg-meta-note { color: var(--el-text-color-secondary); font-size: 11px; }
/* 键盘焦点：整块表格可聚焦，选中行高亮，避免「按了键但看不出选的是哪行」 */
.plg-table-wrap.plg-kb:focus-visible { outline: 2px solid var(--el-color-primary-light-5); outline-offset: 2px; border-radius: 4px; }
.plg-kb-anchor { position: absolute; left: 0; top: 0; width: 1px; height: 1px; pointer-events: none; }
.plg-table :deep(tr.plg-kb-on > td) { background: var(--el-color-primary-light-9) !important; }
.plg-kb-menu { display: flex; flex-direction: column; padding: 2px; }
.plg-kb-menu :deep(.plg-kb-item) { justify-content: flex-start; width: 100%; margin: 0; padding: 6px 10px; height: auto; font-size: 13px; }
/* 动作回执：成功/失败都在卡片里留一条，失败带重试（el-alert 承载图标与配色） */
.plg-receipt { margin-top: 8px; }
.plg-receipt :deep(.el-alert__description) { display: flex; align-items: center; gap: 8px; margin: 2px 0 0; }
.plg-receipt-time { font-size: 12px; color: var(--el-text-color-secondary); }
.plg-swipe { display: block; margin-top: 6px; text-align: right; }
.plg-skeleton { padding: 8px 4px; }
.plg-pager { display: flex; justify-content: flex-end; margin-top: 8px; }
.plg-form { max-width: 620px; }
.plg-field { width: 100%; }
.plg-filter { width: 170px; }
.plg-search { width: 180px; }
.plg-ts { font-variant-numeric: tabular-nums; white-space: nowrap; }
.plg-facets { display: flex; flex-direction: column; gap: 6px; margin: 8px 0; }
.plg-facet { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
.plg-facet-label { font-size: 12px; color: var(--el-text-color-secondary); }
.plg-tree-bar { margin-bottom: 4px; }
.plg-tree-path { margin-left: auto; word-break: break-all; }
.plg-table .plg-tree-dir { cursor: pointer; }
.plg-table .plg-tree-file { color: var(--el-text-color-regular); }
.plg-num { width: 100%; }
.plg-form-acts { display: flex; align-items: center; gap: 10px; padding-left: 96px; }
/* 宽屏下表单排两列：插件页卡片普遍 1100px 宽，单列会让右侧大半空白、
   每张表单还多出一倍纵向滚动 */
@media (min-width: 1200px) {
  /* 只有 3 个以上字段才排两列：单字段表单拉成半宽会显得更空 */
  .plg-form-2col { display: grid; grid-template-columns: 1fr 1fr; column-gap: 24px; max-width: 900px; }
  .plg-form-2col > .el-form-item { min-width: 0; }
  .plg-form-2col > .plg-form-acts { grid-column: 1 / -1; }
}
.plg-hint { color: var(--el-text-color-secondary); font-size: 12px; line-height: 1.5; }
.plg-meta { display: flex; flex-wrap: wrap; align-items: center; gap: 6px; margin-bottom: 6px; }
.plg-text { white-space: pre-wrap; line-height: 1.7; font-size: 13px; }
.plg-pre { margin: 0; padding: 10px; background: var(--el-fill-color-light); border-radius: 6px; font-size: 12px; line-height: 1.5; white-space: pre-wrap; word-break: break-all; font-family: ui-monospace, SFMono-Regular, Menlo, monospace; }
.plg-actions { display: flex; flex-wrap: wrap; gap: 8px; }
.plg-actions-hint { margin-top: 6px; }
.plg-table-hint { margin-top: 6px; }
.plg-result { margin-top: 10px; }
.plg-stream-bar { margin-bottom: 2px; }
.plg-stream-sel { width: 180px; }
.plg-stream-num { width: 130px; }
.plg-stream-out { min-height: 220px; margin-bottom: 8px; }
.plg-stream-in { display: flex; gap: 8px; align-items: center; }
.plg-result-h { display: flex; align-items: center; gap: 8px; margin-bottom: 6px; }
.mono { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; }

@media (max-width: 600px) {
  .plg-card :deep(.el-card__header) { padding: 10px 10px 0; }
  .plg-card :deep(.el-card__body) { padding: 0 10px 10px; }
  .plg-form-acts { padding-left: 0; }
  .plg-form :deep(.el-form-item__label) { width: auto !important; height: auto; line-height: 1.45; }
  .plg-num { width: 100%; }
  .plg-pager { justify-content: center; }
  /* 卡片头：标题与控件一行，说明独占第二行，避免标题被挤成竖排 */
  .plg-sub { flex: 1 1 100%; order: 9; white-space: normal; }
  .plg-card-h { gap: 6px; }
  /* spacer 在窄屏会把下一行的按钮顶走，直接不占位 */
  .plg-card-h .spacer { display: none; }
  .plg-filter { width: 120px; }
  .plg-search { width: 110px; }
  .plg-ts { font-size: 11px; }
  /* 表格宽度由 phoneTableStyle 按列宽之和给出：这里再设 min-width 会让
     只有三列的表也撑到 560px，白白多出一截横向滚动 */
  .plg-table .el-button + .el-button { margin-left: 8px; }
}
/* 监控图表卡片：与平台其他曲线相同的布局与 200px 高度 */
.plg-chart-bar { margin-bottom: 2px; }
.plg-chart-select { min-width: 220px; }
.plg-chart-err { color: var(--el-color-danger); }
.series-tip { margin: -4px 0 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.chart-box { margin-top: 12px; height: 200px; position: relative; display: flex; flex-direction: column; }
.chart-title { flex: none; font-size: 12px; color: var(--el-text-color-secondary); margin-bottom: 4px; }
.chart-box canvas { flex: 1 1 auto; min-height: 0; }
.chart-empty {
  position: absolute; left: 0; right: 0; top: 30px; bottom: 0;
  display: flex; align-items: center; justify-content: center;
  font-size: 12px; color: var(--el-text-color-secondary); pointer-events: none;
}

/* ------------------------------------------------------------ 布局：主区 + 侧区 */
.plg-cards.plg-has-side { display: grid; grid-template-columns: minmax(0, 1.6fr) minmax(300px, 1fr); gap: 14px; align-items: start; }
.plg-cards.plg-has-side > .region-top,
.plg-cards.plg-has-side > .region-bar { grid-column: 1 / -1; }
.plg-cards.plg-has-side > .region-main { grid-column: 1; }
.plg-cards.plg-has-side > .region-side { grid-column: 2; }
@media (max-width: 1100px) {
  .plg-cards.plg-has-side { grid-template-columns: minmax(0, 1fr); }
  .plg-cards.plg-has-side > .region-top,
  .plg-cards.plg-has-side > .region-bar,
  .plg-cards.plg-has-side > .region-main,
  .plg-cards.plg-has-side > .region-side { grid-column: 1; }
}
/* 键值里的占比：数值/总量一行，el-progress 负责条与百分比文字 */
.plg-kv :deep(.el-descriptions__label) { white-space: nowrap; }
.plg-kv :deep(.el-descriptions__content) { word-break: break-word; overflow-wrap: anywhere; }
.plg-kv-prog { display: flex; flex-direction: column; gap: 4px; min-width: 160px; }
.plg-kv-val { display: flex; align-items: baseline; gap: 6px; flex-wrap: wrap; }
.plg-kv-sub { color: var(--el-text-color-secondary); font-size: 12px; }
/* 表格里的占比条：el-progress 自带文本与条 */
.plg-prog { width: 100%; }
/* 选中行高亮（列表驱动右侧详情/日志） */
:deep(.plg-row-sel) td { background: var(--el-color-primary-light-9) !important; }
/* 控制台卡片：工具条用 el-form inline，预设用 el-space，输出区保留等宽 pre */
.plg-console-bar { margin-bottom: 2px; }
.plg-console-bar :deep(.el-form-item) { margin-right: 10px; margin-bottom: 8px; }
.plg-console-field { width: 180px; }
.plg-console-num { width: 110px; }
.plg-console-presets { width: 100%; margin-bottom: 8px; }
.plg-console-head { gap: 8px; margin: 8px 0 6px; }
.plg-console-out { margin: 0; white-space: pre-wrap; word-break: break-word; }
.plg-console-empty { padding: 18px 0; text-align: center; }
/* 抽屉入口、抽屉表单 */
.plg-drawer-entry { gap: 8px; min-height: 32px; flex-wrap: nowrap; }
.plg-drawer-entry .spacer { flex: 1; }
.plg-drawer-acts { display: flex; align-items: center; gap: 8px; margin-top: 12px; }
.plg-detail-body { min-height: 120px; }
.plg-drawer-result { margin-top: 10px; }

/* 底部固定回滚条：el-affix 负责固定，el-alert 负责提示样式 */
.plg-rollbar { width: min(720px, calc(100vw - 24px)); margin: 0 auto; }
.plg-rollbar :deep(.el-alert__description) { margin: 0; }
.plg-rollbar-row { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
.plg-rollbar-txt b { font-variant-numeric: tabular-nums; }


/* ------------------------------------------------------------ deepseek-harness 会话工作台 */
.plg-harness {
  display: flex; height: clamp(460px, 68vh, 680px); min-height: 460px;
  border: 1px solid var(--el-border-color-lighter); border-radius: 12px;
  overflow: hidden; background: var(--el-bg-color);
}
.harness-side {
  width: 248px; flex: 0 0 248px; display: flex; flex-direction: column; gap: 10px;
  padding: 12px; border-right: 1px solid var(--el-border-color-lighter);
  background: var(--el-fill-color-lighter); min-height: 0;
}
.harness-brand {
  display: flex; align-items: center; gap: 6px; font-size: 13px; letter-spacing: 0.01em;
  white-space: nowrap; color: var(--el-text-color-primary);
}
.harness-brand b { font-size: 11px; letter-spacing: 0.14em; font-weight: 700; }
.harness-brand-mark { color: var(--el-color-primary); font-size: 16px; line-height: 1; }
.harness-new { width: 100%; border-radius: 18px; }
.harness-side-head {
  display: flex; align-items: center; justify-content: space-between; padding: 0 2px;
  font-size: 12px; color: var(--el-text-color-secondary);
}
.harness-sessions {
  flex: 1 1 auto; min-height: 0; overflow-y: auto; display: flex; flex-direction: column;
  gap: 4px; padding-right: 2px;
}
.harness-sess-empty {
  padding: 14px 4px; font-size: 12px; line-height: 1.65; color: var(--el-text-color-secondary);
}
.harness-sess {
  padding: 8px 9px; border-radius: 8px; cursor: pointer; border: 1px solid transparent;
  transition: background 0.15s ease, border-color 0.15s ease; outline: none;
}
.harness-sess:hover { background: var(--el-fill-color); }
.harness-sess:focus-visible { border-color: var(--el-color-primary-light-5); }
.harness-sess.on { background: var(--el-color-primary-light-9); border-color: var(--el-color-primary-light-7); }
.harness-sess-title {
  font-size: 12.5px; font-weight: 550; line-height: 1.45; display: -webkit-box;
  -webkit-line-clamp: 2; -webkit-box-orient: vertical; overflow: hidden; word-break: break-word;
}
.harness-sess-sub {
  display: flex; align-items: center; gap: 6px; margin-top: 4px; font-size: 11px;
  color: var(--el-text-color-secondary); min-width: 0;
}
.harness-ws {
  max-width: 110px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap;
  background: var(--el-fill-color); padding: 1px 5px; border-radius: 4px;
}
.harness-main {
  flex: 1 1 auto; min-width: 0; min-height: 0; display: flex; flex-direction: column;
  background: var(--el-bg-color);
}
.harness-head {
  flex: none; display: flex; align-items: center; gap: 10px; padding: 10px 14px;
  border-bottom: 1px solid var(--el-border-color-lighter);
}
.harness-head-main { flex: 1 1 auto; min-width: 0; }
.harness-title {
  font-size: 14px; font-weight: 600; overflow: hidden; text-overflow: ellipsis; white-space: nowrap;
}
.harness-head-sub {
  display: flex; flex-wrap: wrap; align-items: center; gap: 8px; margin-top: 2px;
  font-size: 11px; color: var(--el-text-color-secondary);
}
.harness-head-sub .mono { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 260px; }
.harness-msgs {
  flex: 1 1 auto; min-height: 0; overflow-y: auto; display: flex; flex-direction: column;
  gap: 14px; padding: 18px 18px 12px;
}
.harness-empty { margin: auto; padding: 20px 12px; text-align: center; max-width: 520px; }
.harness-empty-mark { font-size: 32px; color: var(--el-color-primary); line-height: 1; }
.harness-empty-title { font-size: 21px; font-weight: 650; margin: 12px 0 8px; letter-spacing: 0.02em; }
.harness-empty-lead { font-size: 12.5px; line-height: 1.75; color: var(--el-text-color-secondary); }
.harness-msg { display: flex; }
.harness-msg.user { justify-content: flex-end; }
.harness-bubble {
  max-width: 86%; padding: 10px 13px; border-radius: 12px; background: var(--el-fill-color-light);
  font-size: 13px; line-height: 1.7; word-break: break-word; overflow-wrap: anywhere;
}
.harness-msg.assistant .harness-bubble {
  border: 1px solid var(--el-border-color-lighter); background: var(--el-bg-color);
}
.harness-msg.user .harness-bubble {
  max-width: 78%; background: var(--el-color-primary-light-8);
  border: 1px solid var(--el-color-primary-light-7);
}
.harness-plain { white-space: pre-wrap; }
.harness-bubble :deep(.md-code) { margin: 8px 0; }
.harness-thinking { display: flex; align-items: center; gap: 5px; }
.harness-thinking .dot {
  width: 5px; height: 5px; border-radius: 50%; background: var(--el-text-color-secondary);
  animation: harness-blink 1.2s infinite;
}
.harness-thinking .dot:nth-child(2) { animation-delay: 0.2s; }
.harness-thinking .dot:nth-child(3) { animation-delay: 0.4s; }
@keyframes harness-blink { 0%, 100% { opacity: 0.25; } 50% { opacity: 1; } }
.harness-err { margin: 0 14px 8px; flex: none; }
.harness-composer { flex: none; padding: 10px 14px 12px; }
.harness-box {
  border: 1px solid var(--el-border-color); border-radius: 14px; padding: 8px 10px;
  background: var(--el-bg-color); transition: border-color 0.15s ease, box-shadow 0.15s ease;
}
.harness-box:focus-within {
  border-color: var(--el-color-primary); box-shadow: 0 0 0 3px var(--el-color-primary-light-9);
}
.harness-input :deep(.el-textarea__inner) {
  box-shadow: none !important; background: transparent; padding: 2px 0;
  font-size: 13px; line-height: 1.65;
}
.harness-tools { display: flex; align-items: flex-end; gap: 8px; margin-top: 6px; flex-wrap: nowrap; }
.harness-selects {
  display: flex; align-items: center; gap: 6px; flex: 1 1 auto; min-width: 0; flex-wrap: wrap;
}
.harness-sel { width: 130px; }
.harness-sel-model { width: 220px; }
.harness-send { flex: none; align-self: flex-end; }
.harness-foot {
  display: flex; align-items: center; gap: 8px; margin-top: 6px;
  font-size: 11.5px; color: var(--el-text-color-secondary);
}
.harness-side-drawer :deep(.el-drawer__body) { padding: 12px; }
.harness-side-drawer-body { display: flex; flex-direction: column; gap: 10px; height: 100%; min-height: 0; }
.harness-cfg-sel { width: 100%; }
.harness-cfg-hint { margin-top: 4px; }
@media (max-width: 768px) {
  .plg-harness { height: 72vh; min-height: 480px; }
  .harness-head { padding: 8px 10px; gap: 8px; }
  .harness-msgs { padding: 12px 10px 8px; }
  .harness-composer { padding: 8px 10px 10px; }
  .harness-sel { width: 112px; }
  .harness-sel-model { width: 140px; }
  .harness-head-sub .mono { max-width: 150px; }
  .harness-empty-title { font-size: 18px; }
  .harness-foot span:last-child { display: none; }
}
</style>

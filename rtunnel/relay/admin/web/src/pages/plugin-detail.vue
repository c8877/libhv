<template>
  <div class="panel">
    <div class="panel-head pd-head">
      <el-button text class="back" @click="back">
        <el-icon><ArrowLeft /></el-icon>返回
      </el-button>
      <div class="pd-title">
        <h2>{{ item.name || id }}</h2>
        <div class="pd-identity">
          <el-tag size="small" effect="plain" class="pd-kind">{{ kindLabel }}</el-tag>
          <el-tag size="small" effect="plain" class="pd-id">{{ item.id || id }}</el-tag>
        </div>
      </div>
      <span class="spacer" />
      <div class="pd-actions">
        <el-button v-if="kind === 'agent'" type="primary" :disabled="!canWrite || !latest" @click="deploy()">部署…</el-button>
        <el-button v-else-if="kind === 'relay'" type="primary" :disabled="!canWrite || !latest" :loading="relayBusy"
                   @click="installRelay(latest)">安装到本 relay…</el-button>
        <el-button v-else type="primary" :disabled="!latest" @click="copyInstallCmd(latest)">复制安装命令</el-button>
        <el-button :disabled="!latest" @click="download(latest)">下载最新版</el-button>
        <el-button :loading="loading" @click="load">刷新</el-button>
      </div>
    </div>

    <div class="pd-top">
      <div v-if="item.description" class="pd-desc">{{ item.description }}</div>

    <div class="pd-meta">
      <template v-if="latest">
        <el-tag size="small" type="success" effect="plain">最新 {{ latest.version }}</el-tag>
        <span class="mono">{{ latest.arch }}</span>
        <span>{{ bytes(latest.size) }}</span>
        <span class="muted">{{ fmtTime(latest.mtime_ms) }}</span>
      </template>
      <span class="muted">{{ versionCount }} 个版本 · {{ versions.length }} 个构建</span>
      <template v-if="kind === 'relay'">
        <el-tag v-if="relayItem" size="small" :type="relayItem.loaded ? 'success' : 'warning'" effect="plain">
          本 relay {{ relayItem.loaded ? '已加载' : '未加载' }} v{{ relayItem.active_version || relayItem.version || '' }}
        </el-tag>
        <el-tag v-else size="small" type="info" effect="plain">本 relay 未安装</el-tag>
      </template>
    </div>

    <div class="pd-summary">
      <div class="pd-summary-main">
        <el-tag v-if="item.state" size="small" :type="stateTypeOf(item.state)">
          {{ stateLabelOf(item.state) }}
        </el-tag>
        <el-tag v-if="badgeOf('verified')" size="small" type="success" effect="plain">已认证</el-tag>
        <el-tag v-if="badgeOf('official')" size="small" effect="plain">官方</el-tag>
        <el-tag v-if="badgeOf('featured')" size="small" type="warning" effect="plain">推荐</el-tag>
        <span v-if="item.publisher && (item.publisher.name || item.publisher.devkey)" class="pd-pub">
          <el-link type="primary" :underline="false" @click="goDevelopers">
            {{ item.publisher.name || item.publisher.devkey }}
          </el-link>
          <span v-if="item.publisher.devkey" class="muted mono small">{{ item.publisher.devkey }}</span>
          <el-tag v-if="item.publisher.verified" size="small" type="success" effect="plain">已认证</el-tag>
        </span>
        <span class="pd-divider" />
        <span class="muted small">{{ typeName(item.type) }} / {{ categoryName(item.category) }}</span>
        <span class="pd-rating">
          <el-rate :model-value="Number(item.stats?.rating_avg || 0)" disabled allow-half size="small" />
          <span class="muted small">
            {{ Number(item.stats?.rating_avg || 0).toFixed(1) }} ({{ item.stats?.rating_count || 0 }})
          </span>
        </span>
        <span class="muted small">下载 {{ item.stats?.download_count || 0 }} · 安装 {{ item.stats?.install_count || 0 }}</span>
      </div>
      <div v-if="(item.tags || []).length" class="pd-tags">
        <el-tag v-for="t in (item.tags || []).slice(0, 6)" :key="t" size="small" effect="plain">{{ t }}</el-tag>
      </div>
    </div>
    </div>

    <el-tabs v-model="tab" class="pd-tabs">
      <el-tab-pane label="概览" name="overview" lazy>
        <el-descriptions :column="isPhone ? 1 : 2" border size="small" class="pd-overview">
          <el-descriptions-item label="插件">
            <span class="mono">{{ kind }}/{{ item.id || id }}</span>
            <el-tag size="small" :type="stateTypeOf(item.state)" class="pd-ml">
              {{ stateLabelOf(item.state || 'published') }}
            </el-tag>
          </el-descriptions-item>
          <el-descriptions-item label="开发者">
            <template v-if="item.publisher && (item.publisher.name || item.publisher.devkey)">
              <el-link type="primary" :underline="false" @click="goDevelopers">
                {{ item.publisher.name || item.publisher.devkey }}
              </el-link>
              <span class="muted mono small pd-ml">{{ item.publisher.devkey }}</span>
              <el-tag v-if="item.publisher.verified" size="small" type="success" effect="plain" class="pd-ml">已认证</el-tag>
            </template>
            <span v-else class="muted">—</span>
          </el-descriptions-item>
          <el-descriptions-item label="类型 / 分类">
            {{ typeName(item.type) }}<span class="muted">（{{ item.type || '—' }}）</span> /
            {{ categoryName(item.category) }}<span class="muted">（{{ item.category || '—' }}）</span>
          </el-descriptions-item>
          <el-descriptions-item label="许可证">{{ item.license || '—' }}</el-descriptions-item>
          <el-descriptions-item label="标签">
            <el-tag v-for="t in (item.tags || [])" :key="t" size="small" effect="plain" class="pd-tag">{{ t }}</el-tag>
            <span v-if="!(item.tags || []).length" class="muted">—</span>
          </el-descriptions-item>
          <el-descriptions-item label="关键词">
            <el-tag v-for="t in (item.keywords || [])" :key="t" size="small" effect="plain" class="pd-tag">{{ t }}</el-tag>
            <span v-if="!(item.keywords || []).length" class="muted">—</span>
          </el-descriptions-item>
          <el-descriptions-item label="主页">
            <el-link v-if="item.homepage" type="primary" :href="item.homepage" target="_blank" :underline="false">
              {{ item.homepage }}
            </el-link>
            <span v-else class="muted">—</span>
          </el-descriptions-item>
          <el-descriptions-item label="仓库">
            <el-link v-if="item.repository" type="primary" :href="item.repository" target="_blank" :underline="false">
              {{ item.repository }}
            </el-link>
            <span v-else class="muted">—</span>
          </el-descriptions-item>
          <el-descriptions-item label="最新版本">
            <span class="mono">{{ item.latest_version || latest?.version || '—' }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="更新时间">{{ fmtTime(item.updated_ms || latest?.mtime_ms) }}</el-descriptions-item>
          <el-descriptions-item label="统计">
            下载 {{ item.stats?.download_count || 0 }} · 安装 {{ item.stats?.install_count || 0 }} ·
            评分 {{ Number(item.stats?.rating_avg || 0).toFixed(1) }}（{{ item.stats?.rating_count || 0 }}）
          </el-descriptions-item>
          <el-descriptions-item label="热度">{{ Number(item.stats?.hot_score || 0).toFixed(1) }}</el-descriptions-item>
        </el-descriptions>
        <el-alert v-if="(item.recommendations || []).length" type="warning" :closable="false" show-icon
                  class="pd-alert pd-rec" :title="'平台推荐位：' + recText">
          <span class="muted small">运营推荐会在插件市场「发现」页优先展示</span>
        </el-alert>
        <div v-if="item.description" class="pd-desc-block">
          <div class="pd-sec-title">简介</div>
          <div>{{ item.description }}</div>
        </div>
      </el-tab-pane>

      <el-tab-pane label="版本" name="ver">
        <div class="pd-ver-bar">
          <span class="muted">{{ shownVersions.length }} 个构建</span>
          <el-select v-if="archs.length > 1" v-model="archFilter" size="small" class="pd-arch">
            <el-option label="全部架构" value="__all" />
            <el-option v-for="a in archs" :key="a" :label="a" :value="a" />
          </el-select>
          <span class="spacer" />
          <el-button v-if="kind === 'agent'" size="small" :loading="cmp.busy" @click="compareDevices">对比设备版本</el-button>
        </div>
        <el-table :data="pagedVersions" v-loading="loading" size="small" class="pd-table">
          <el-table-column label="版本" :width="isPhone ? 0 : 150">
            <template #default="{ row }">
              <span class="mono">{{ row.version }}</span>
              <el-tag v-if="row === versions[0]" size="small" type="success"
                      effect="plain" class="pd-latest">最新</el-tag>
              <div v-if="isPhone" class="pd-cell-sub">
                <div class="pd-cell-line">
                  <span class="mono">{{ row.arch }}</span>
                  <span>{{ bytes(row.size) }}</span>
                  <span class="muted">{{ fmtTime(row.mtime_ms) }}</span>
                </div>
                <div v-if="row.changelog" class="pd-cell-desc">{{ row.changelog }}</div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="架构" width="90">
            <template #default="{ row }"><span class="mono">{{ row.arch }}</span></template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="大小" width="92">
            <template #default="{ row }">{{ bytes(row.size) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="更新时间" width="150">
            <template #default="{ row }">{{ fmtTime(row.mtime_ms) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" prop="changelog" label="变更记录" min-width="140"
                           show-overflow-tooltip />
          <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : (kind === 'agent' ? 210 : 248)">
            <template #default="{ row }">
              <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onVerAction(c, row)">
                <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                <template #dropdown>
                  <el-dropdown-menu>
                    <el-dropdown-item command="doc" :disabled="!row.doc">说明</el-dropdown-item>
                    <el-dropdown-item command="download">下载</el-dropdown-item>
                    <el-dropdown-item v-if="kind === 'agent'" command="deploy" :disabled="!canWrite">部署…</el-dropdown-item>
                    <el-dropdown-item v-if="kind === 'relay'" command="install" :disabled="!canWrite">安装到本 relay…</el-dropdown-item>
                    <el-dropdown-item v-if="kind === 'client'" command="copy">复制安装命令</el-dropdown-item>
                    <el-dropdown-item command="remove" :disabled="!canWrite" divided>删除版本</el-dropdown-item>
                  </el-dropdown-menu>
                </template>
              </el-dropdown>
              <template v-else>
                <el-button link type="primary" size="small" :disabled="!row.doc"
                           @click="openDoc(row)">说明</el-button>
                <el-button link type="primary" size="small" @click="download(row)">下载</el-button>
                <el-button v-if="kind === 'agent'" link type="primary" size="small" :disabled="!canWrite"
                           @click="deploy(row)">部署…</el-button>
                <el-button v-if="kind === 'relay'" link type="primary" size="small" :disabled="!canWrite"
                           @click="installRelay(row)">安装到本 relay…</el-button>
                <el-button v-if="kind === 'client'" link type="primary" size="small"
                           @click="copyInstallCmd(row)">复制安装命令</el-button>
                <el-button link type="danger" size="small" :disabled="!canWrite"
                           @click="removeVer(row)">删除</el-button>
              </template>
            </template>
          </el-table-column>
          <template #empty><el-empty description="没有版本" :image-size="54" /></template>
        </el-table>

        <div v-if="shownVersions.length > verPer" class="list-pager">
          <el-pagination v-model:current-page="verPage" :page-size="verPer" :total="shownVersions.length"
                         layout="prev, pager, next, total" background />
        </div>
      </el-tab-pane>

      <el-tab-pane label="说明" name="doc">
        <div class="pd-doc-bar">
          <el-select v-model="docVer" size="small" class="w200" @change="loadDoc">
            <el-option v-for="v in versions" :key="v.version + v.arch"
                       :label="v.version + ' · ' + v.arch" :value="v.version + '|' + v.arch" />
          </el-select>
          <span class="muted">仅列出入库时带 Markdown 的版本</span>
        </div>
        <MarkdownView v-if="doc.text" :source="doc.text" />
        <el-empty v-else description="该版本没有说明文档" :image-size="54" />
      </el-tab-pane>

      <el-tab-pane v-if="kind === 'relay'" label="本机状态与界面" name="relay">
        <div class="pd-relay-bar">
          <template v-if="relayItem">
            <el-tag size="small" :type="relayItem.loaded ? 'success' : 'warning'" effect="plain">
              {{ relayItem.loaded ? '已加载' : '未加载' }}
            </el-tag>
            <span class="mono">v{{ relayItem.active_version || relayItem.version || '' }}</span>
            <span class="muted">启用 {{ relayItem.enabled ? '是' : '否' }}</span>
            <span v-if="relayItem.previous_version" class="muted">上一版本 {{ relayItem.previous_version }}</span>
          </template>
          <span v-else class="muted">本 relay 未安装该插件</span>
          <span class="spacer" />
          <el-button size="small" @click="reloadRelay">刷新</el-button>
          <template v-if="relayItem">
            <el-button v-if="!relayItem.enabled || !relayItem.loaded" size="small" :disabled="!canWrite"
                       :loading="relayBusy" @click="relayAction('load')">加载</el-button>
            <el-button v-if="relayItem.loaded" size="small" :disabled="!canWrite"
                       :loading="relayBusy" @click="relayAction('unload')">卸载</el-button>
            <el-button size="small" :disabled="!canWrite" :loading="relayBusy"
                       @click="relayAction('reload')">重载</el-button>
            <el-button v-if="relayItem.previous_version" size="small" :disabled="!canWrite"
                       :loading="relayBusy" @click="relayAction('rollback')">回滚到 {{ relayItem.previous_version }}</el-button>
            <el-button size="small" type="danger" plain :disabled="!canWrite"
                       :loading="relayBusy" @click="removeRelay">移除</el-button>
          </template>
          <el-button v-else size="small" type="primary" :disabled="!canWrite || !latest"
                     :loading="relayBusy" @click="installRelay(latest)">安装最新版</el-button>
        </div>
        <el-alert v-if="relaySchemaNote" type="warning" :closable="false" show-icon
                  :title="relaySchemaNote" class="pd-alert" />
        <template v-if="relayItem">
          <el-alert v-if="!relayItem.enabled" type="info" :closable="false" show-icon
                    title="插件已停用，界面暂时只读" class="pd-alert" />
          <el-skeleton v-if="relaySchemaLoading" :rows="6" animated />
          <template v-else-if="relayCards.length">
            <el-segmented v-if="relayNavOptions.length > 1" v-model="relayState.cat"
                          :options="relayNavOptions" size="small" class="pd-cats" />
            <PluginCards
              :key="id + '@' + (relayItem.active_version || '') + '#' + relayState.cat"
              :cards="relayCards"
              devid="relay"
              :plugin-id="id"
              :is-local="true"
              :write-ops="relayWriteOps"
              :op-perms="relayOpPerms"
              :can-write="canWrite && relayItem.enabled"
              :available="relayItem.enabled"
              :transport="relayTransport"
              @loaded="onRelayLoaded"
            />
          </template>
          <el-empty v-else description="该插件没有提供界面（只有接口）" :image-size="54" />
        </template>
      </el-tab-pane>

      <el-tab-pane v-if="kind === 'client'" label="安装与使用" name="guide">
        <el-alert type="info" :closable="false" show-icon class="pd-alert"
                  title="Client 插件安装在运行 rtunnel-client 的本机，由命令行或本地控制台管理；仓库里的包面向对应架构的客户端机器" />
        <el-descriptions :column="1" border size="small" class="pd-guide">
          <el-descriptions-item label="安装命令">
            <div class="pd-cmd-row">
              <code class="mono pd-cmd">{{ installCmd }}</code>
              <el-button link type="primary" size="small" @click="copyLine(installCmd)">复制</el-button>
            </div>
            <div class="muted pd-cmd-tip">atk 令牌文件里的令牌需要 plugin.read 权限；--rt 为当前管理台地址</div>
          </el-descriptions-item>
          <el-descriptions-item label="查看本机已装">
            <div class="pd-cmd-row">
              <code class="mono pd-cmd">rtunnel-client client-plugin list --json</code>
              <el-button link type="primary" size="small" @click="copyLine('rtunnel-client client-plugin list --json')">复制</el-button>
            </div>
          </el-descriptions-item>
          <el-descriptions-item label="调用接口">
            <div class="pd-cmd-row">
              <code class="mono pd-cmd">{{ callCmd }}</code>
              <el-button link type="primary" size="small" @click="copyLine(callCmd)">复制</el-button>
            </div>
          </el-descriptions-item>
          <el-descriptions-item label="查看插件说明">
            <div class="pd-cmd-row">
              <code class="mono pd-cmd">{{ docCmd }}</code>
              <el-button link type="primary" size="small" @click="copyLine(docCmd)">复制</el-button>
            </div>
          </el-descriptions-item>
          <el-descriptions-item label="本地控制台">
            <div class="pd-cmd-row">
              <code class="mono pd-cmd">rtunnel-client --web 127.0.0.1:8082</code>
              <el-button link type="primary" size="small" @click="copyLine('rtunnel-client --web 127.0.0.1:8082')">复制</el-button>
            </div>
            <div class="muted pd-cmd-tip">打开控制台后进入「插件」页，可在页面里安装、启停、看说明并直接操作插件界面</div>
          </el-descriptions-item>
        </el-descriptions>
      </el-tab-pane>

      <el-tab-pane label="评分与评论" name="reviews" lazy>
        <PluginReviews :kind="kind" :plugin-id="id"
                       :plugin-state="item.state || (item.profile && item.profile.state) || 'published'"
                       :default-version="latest ? latest.version : ''"
                       @changed="onReviewsChanged" />
      </el-tab-pane>

      <el-tab-pane label="相似推荐" name="similar" lazy>
        <AsyncState v-if="!similarRows.length" :empty="true" empty-text="暂无相似插件" />
        <template v-else>
          <el-table :data="pagedSimilar" size="small" class="pd-table">
            <el-table-column label="插件" min-width="isPhone ? 0 : 200">
              <template #default="{ row }">
                <div class="pd-sim-name">
                  <el-link type="primary" :underline="false" @click="goPlugin(row)">{{ row.name }}</el-link>
                  <el-tag v-if="row.state === 'deprecated'" size="small" type="info">已废弃</el-tag>
                </div>
                <div class="muted small mono">{{ row.kind }}/{{ row.id }}</div>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="类型 / 分类" width="140">
              <template #default="{ row }">
                <div>{{ typeName(row.type) }}</div>
                <div class="muted small">{{ categoryName(row.category) }}</div>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="开发者" width="130">
              <template #default="{ row }">{{ row.publisher?.name || row.publisher?.devkey || '—' }}</template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="评分" width="140">
              <template #default="{ row }">
                <el-rate :model-value="Number(row.stats?.rating_avg || 0)" disabled allow-half size="small" />
                <span class="muted small">({{ row.stats?.rating_count || 0 }})</span>
              </template>
            </el-table-column>
            <el-table-column label="相似推荐理由" min-width="150">
              <template #default="{ row }">
                <div>{{ row.reason || '—' }}</div>
                <div class="muted small">相似度 {{ (Number(row.similarity || 0) * 100).toFixed(0) }}%</div>
              </template>
            </el-table-column>
            <el-table-column label="操作" width="80">
              <template #default="{ row }">
                <el-button link type="primary" size="small" @click="goPlugin(row)">详情</el-button>
              </template>
            </el-table-column>
            <template #empty><el-empty description="暂无相似插件" :image-size="54" /></template>
          </el-table>
          <div class="list-pager">
            <el-pagination v-model:current-page="similarPage" :page-size="20" :total="similarRows.length"
                           layout="prev, pager, next, total" background />
          </div>
        </template>
      </el-tab-pane>

      <el-tab-pane v-if="kind === 'agent'" name="jobs">
        <template #label>
          <span>部署记录<el-badge v-if="activeJobs" :value="activeJobs" type="warning" class="pd-badge" /></span>
        </template>
        <div class="pd-jobs-bar">
          <span class="muted">{{ jobs.length }} 条 · 进行中 {{ activeJobs }}</span>
          <span class="spacer" />
          <el-button size="small" :loading="jobLoading" @click="loadJobs">刷新</el-button>
        </div>
        <el-table :data="pagedJobs" v-loading="jobLoading" size="small" class="pd-table">
          <el-table-column label="设备" min-width="140">
            <template #default="{ row }">
              <div class="mono">{{ row.devid }}</div>
              <div v-if="isPhone" class="pd-cell-sub">
                <div class="pd-cell-line">
                  <span>{{ actionLabel(row.action) }}</span>
                  <span class="muted">{{ row.version }}</span>
                  <span class="muted">{{ fmtTime(row.finished_ms || row.started_ms || row.created_ms) }}</span>
                </div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="动作" width="110">
            <template #default="{ row }">{{ actionLabel(row.action) }}</template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="版本" width="140">
            <template #default="{ row }">
              <span class="mono">{{ row.version || '—' }}</span>
              <span v-if="row.arch" class="muted"> · {{ row.arch }}</span>
            </template>
          </el-table-column>
          <el-table-column label="状态" :width="isPhone ? 96 : 110">
            <template #default="{ row }">
              <el-tag size="small" :type="statusType(row.status)">{{ statusLabel(row.status, row.phase) }}</el-tag>
              <div v-if="isPhone && row.error" class="pd-cell-err">{{ jobError(row.error) }}</div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="错误" min-width="140" show-overflow-tooltip>
            <template #default="{ row }">
              <span v-if="row.error">{{ jobError(row.error) }}</span>
              <span v-else class="muted">—</span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="时间" width="150">
            <template #default="{ row }">{{ fmtTime(row.finished_ms || row.started_ms || row.created_ms) }}</template>
          </el-table-column>
          <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 70 : 130">
            <template #default="{ row }">
              <el-dropdown v-if="isPhone" trigger="click" @command="(c) => onJobAction(c, row)">
                <el-button size="small">操作<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                <template #dropdown>
                  <el-dropdown-menu>
                    <el-dropdown-item v-if="row.status === 'success'" command="open">查看界面</el-dropdown-item>
                    <el-dropdown-item v-if="isFailed(row.status)" command="retry">重试</el-dropdown-item>
                  </el-dropdown-menu>
                </template>
              </el-dropdown>
              <template v-else>
                <el-button v-if="row.status === 'success'" link type="primary" size="small"
                           @click="openDevicePlugin(row)">查看界面</el-button>
                <el-button v-if="isFailed(row.status)" link type="primary" size="small"
                           :disabled="!canWrite" @click="retryJob(row)">重试</el-button>
              </template>
            </template>
          </el-table-column>
          <template #empty><el-empty description="这个插件还没有部署记录" :image-size="54" /></template>
        </el-table>

        <div v-if="jobs.length > jobPer" class="list-pager">
          <el-pagination v-model:current-page="jobPage" :page-size="jobPer" :total="jobs.length"
                         layout="prev, pager, next, total" background />
        </div>
      </el-tab-pane>
    </el-tabs>

    <el-dialog v-if="kind === 'agent'" v-model="cmp.open" :title="'设备上的 ' + (item.name || id)"
               :width="isPhone ? '94%' : '680px'">
      <div class="pd-cmp-bar">
        <span class="muted">{{ cmp.summary }}</span>
        <span class="spacer" />
        <el-button size="small" :loading="cmp.busy" @click="compareDevices">重新对比</el-button>
      </div>
      <el-table :data="cmp.rows" v-loading="cmp.busy" size="small" class="pd-table">
        <el-table-column label="设备" min-width="150">
          <template #default="{ row }">
            <div class="mono">{{ row.devid }}</div>
            <div v-if="isPhone" class="pd-cell-sub">
              <div class="pd-cell-line">
                <span class="mono">{{ row.cur || '未安装' }}</span>
              </div>
            </div>
          </template>
        </el-table-column>
        <el-table-column v-if="!isPhone" label="当前版本" width="140">
          <template #default="{ row }">
            <span class="mono">{{ row.cur || '—' }}</span>
          </template>
        </el-table-column>
        <el-table-column label="状态" width="110">
          <template #default="{ row }">
            <el-tag size="small" :type="cmpTagType(row.state)">{{ row.state }}</el-tag>
          </template>
        </el-table-column>
        <el-table-column :label="isPhone ? '' : '操作'" :width="isPhone ? 74 : 110">
          <template #default="{ row }">
            <el-button link type="primary" size="small"
                       :disabled="!canWrite || !row.online || !latest"
                       @click="deployTo(row)">部署…</el-button>
          </template>
        </el-table-column>
        <template #empty><el-empty description="没有可对比的设备" :image-size="54" /></template>
      </el-table>
    </el-dialog>

    <DeployDialog ref="deployDlg" @created="onDeployed" />
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { usePaged } from '@/shared/usePaged.js'
import { bytesIec as bytes, timeShort as fmtTime, cmpVersion, copyText } from '@/shared/utils.js'
import { can } from '@/shared/store.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { schemaNote } from '@/shared/plugin-schema.js'
import MarkdownView from '@/components/MarkdownView.vue'
import AsyncState from '@/components/AsyncState.vue'
import DeployDialog from '@/components/plugin/DeployDialog.vue'
import PluginCards from '@/components/plugin/PluginCards.vue'
import PluginReviews from '@/components/plugin/PluginReviews.vue'
import { loadTaxonomy, typeName, categoryName } from '@/shared/plugin-taxonomy.js'
import {
  actionLabel, isDone, isFailed, jobError, statusLabel, statusType,
} from '@/shared/plugin-actions.js'

const route = useRoute()
const router = useRouter()
const { isPhone } = useBreakpoint()

const KIND_NAMES = ['agent', 'relay', 'client']
const KIND_LABEL = { agent: 'Agent 插件', relay: 'Relay 插件', client: 'Client 插件' }
const kind = computed(() => {
  const k = String(route.params.kind || '')
  return KIND_NAMES.includes(k) ? k : 'agent'
})
const kindLabel = computed(() => KIND_LABEL[kind.value] || '')
const id = computed(() => String(route.params.id || ''))
const baseApi = computed(() => '/api/v1/plugins/' + kind.value + '/' + encodeURIComponent(id.value))
const canWrite = computed(() => can('plugin.write'))

const item = ref({})
const versions = ref([])
const loading = ref(false)
const tab = ref('ver')

const docVer = ref('')
const doc = reactive({ text: '' })

const jobs = ref([])
const jobLoading = ref(false)
const deployDlg = ref(null)

const latest = computed(() => versions.value[0] || null)
const versionCount = computed(() => new Set(versions.value.map((v) => v.version)).size)
const activeJobs = computed(() => jobs.value.filter((j) => !isDone(j.status)).length)

// 概览/相似推荐
const similarRows = computed(() => (item.value.similar || []))
const { page: similarPage, rows: pagedSimilar } = usePaged(similarRows, { per: 20 })
const recText = computed(() => (item.value.recommendations || [])
  .map((r) => ({ featured: '精选推荐', banner: '横幅', kind_top: '分类置顶', category_top: '功能置顶' }[r.slot] || r.slot) +
    (r.remark ? '（' + r.remark + '）' : '')).join('、'))
function badgeOf(key) {
  return Array.isArray(item.value.badges) && item.value.badges.includes(key)
}
function stateLabelOf(s) {
  return { pending: '待审核', rejected: '已驳回', published: '已发布', unlisted: '已下架',
    deprecated: '已废弃' }[s] || s || '已发布'
}
function stateTypeOf(s) {
  if (s === 'pending') return 'warning'
  if (s === 'rejected') return 'danger'
  if (s === 'unlisted' || s === 'deprecated') return 'info'
  return 'success'
}
function goDevelopers() {
  router.push({ path: '/plugins', query: { view: 'publish', sub: 'developers' } })
}
function goPlugin(row) {
  if (!row) return
  const k = String(row.kind || 'agent')
  router.push({ path: '/plugins/' + k + '/' + encodeURIComponent(row.id || '') })
}
async function onReviewsChanged() {
  await load()
}

// 版本表按架构筛选：同一个插件常有 armv7l/x86_64 两份，混在一起很难找
const archFilter = ref('__all')
const archs = computed(() => Array.from(new Set(versions.value.map((v) => v.arch))).sort())
const shownVersions = computed(() => (archFilter.value === '__all'
  ? versions.value
  : versions.value.filter((v) => v.arch === archFilter.value)))
const { page: verPage, per: verPer, rows: pagedVersions } =
  usePaged(shownVersions, { per: 20, reset: [archFilter] })
const { page: jobPage, per: jobPer, rows: pagedJobs } = usePaged(jobs, { per: 20 })

// 设备版本对比：仓库里是「有什么」，这里回答「谁在用哪一版」
const cmp = reactive({ open: false, busy: false, rows: [], summary: '' })

// relay 本机状态与界面
const relayState = reactive({ item: null, schema: null, schemaLoading: false, cat: '' })
const relayBusy = ref(false)
const relayItem = computed(() => relayState.item)
const relayUi = computed(() => (relayState.schema && relayState.schema.schema) || {})
const relayNav = computed(() => (Array.isArray(relayUi.value.nav) ? relayUi.value.nav : []))
const relayNavOptions = computed(() => relayNav.value.map((g) => ({ label: g.label || g.id, value: g.id })))
const relayCards = computed(() => {
  const nav = relayNav.value
  if (nav.length) {
    const g = nav.find((x) => x.id === relayState.cat) || nav[0]
    return (g && Array.isArray(g.cards)) ? g.cards : []
  }
  return Array.isArray(relayUi.value.cards) ? relayUi.value.cards : []
})
const relaySchemaNote = computed(() => schemaNote(relayState.schema && relayState.schema.schema_version))
const relayWriteOps = computed(() => ((relayItem.value && relayItem.value.ops) || [])
  .filter((o) => o.write).map((o) => o.name))
const relayOpPerms = computed(() => {
  const m = {}
  for (const op of relayWriteOps.value) m[op] = 'plugin.write'
  return m
})
const relayTransport = {
  call(pid, op, params) {
    return Api.post('/api/v1/relay-plugins/' + encodeURIComponent(pid) + '/call',
      { op, params: params || {} })
  },
}

// client 安装与使用命令
const origin = computed(() => (typeof window !== 'undefined' && window.location ? window.location.origin : ''))
const installCmd = computed(() => {
  const v = latest.value || {}
  return 'rtunnel-client client-plugin install --id ' + id.value +
    (v.version ? ' --version ' + v.version : '') +
    (v.arch ? ' --arch ' + v.arch : '') +
    ' --rt ' + origin.value + ' --atk-file <atk 令牌文件>'
})
const callCmd = computed(() => 'rtunnel-client client-plugin call --id ' + id.value + ' --op <op> --params \'{}\'')
const docCmd = computed(() => 'rtunnel-client client-plugin doc --id ' + id.value)

function stateOf(cur) {
  if (!cur) return '未安装'
  if (!latest.value) return '仓库无版本'
  const d = cmpVersion(cur, latest.value.version)
  if (d === 0) return '已是最新'
  return d < 0 ? '可升级' : '高于仓库'
}

function cmpTagType(state) {
  if (state === '已是最新') return 'success'
  if (state === '可升级') return 'warning'
  if (state === '未安装') return 'info'
  if (state === '读取失败') return 'danger'
  return 'info'
}

function back() {
  router.push({ path: '/plugins', query: { tab: kind.value } })
}

async function load() {
  loading.value = true
  try {
    const r = await Api.get(baseApi.value)
    item.value = r || {}
    versions.value = (r && r.versions) || []
    if (!docVer.value && versions.value.length) {
      docVer.value = versions.value[0].version + '|' + versions.value[0].arch
    }
    if (!versions.value.length) {
      ElMessage.warning('这个插件已经没有版本了')
      back()
    }
  } catch (e) {
    ElMessage.error('读取插件失败：' + (e.message || e))
  } finally {
    loading.value = false
  }
}

async function loadJobs() {
  jobLoading.value = true
  try {
    const r = await Api.get('/api/v1/plugins/jobs')
    jobs.value = ((r && r.items) || []).filter((j) => j.plugin === id.value)
  } catch (e) {
    jobs.value = []
  } finally {
    jobLoading.value = false
  }
}

function openDoc(v) {
  docVer.value = v.version + '|' + v.arch
  tab.value = 'doc'
  loadDoc()
}

let docSeq = 0
async function loadDoc() {
  const seq = ++docSeq
  const [version, arch] = String(docVer.value || '').split('|')
  doc.text = ''
  if (!version) return
  try {
    const r = await fetch(baseApi.value + '/doc?version=' +
      encodeURIComponent(version) + '&arch=' + encodeURIComponent(arch),
      { headers: { 'X-Requested-With': 'fetch' } })
    const text = r.ok ? await r.text() : ''
    if (seq === docSeq) doc.text = text
  } catch (e) {
    if (seq === docSeq) doc.text = ''
  }
}

function download(v) {
  if (!v) return
  const url = v.download || (baseApi.value + '/download?version=' +
    encodeURIComponent(v.version) + '&arch=' + encodeURIComponent(v.arch))
  window.open(url, '_blank')
}

function copyLine(cmd) {
  copyText(cmd)
  ElMessage.success('已复制')
}

function copyInstallCmd(v) {
  const ver = (v && v.version) || (latest.value && latest.value.version) || ''
  const arch = (v && v.arch) || (latest.value && latest.value.arch) || ''
  const cmd = 'rtunnel-client client-plugin install --id ' + id.value +
    (ver ? ' --version ' + ver : '') + (arch ? ' --arch ' + arch : '') +
    ' --rt ' + origin.value + ' --atk-file <atk 令牌文件>'
  copyText(cmd)
  ElMessage.success('已复制安装命令')
}

function deploy(v) {
  deployDlg.value && deployDlg.value.openWith({ id: id.value, name: item.value.name, versions: versions.value }, v)
}

// 从对比表直接部署到这一台：版本默认最新，用户仍可在对话框里改
function deployTo(row) {
  if (!row || !row.devid) return
  deployDlg.value && deployDlg.value.openWith(
    { id: id.value, name: item.value.name, versions: versions.value }, null, [row.devid])
}

let relaySeq = 0
let relaySchemaSeq = 0
async function loadRelay() {
  if (kind.value !== 'relay') return
  const seq = ++relaySeq
  try {
    const r = await Api.get('/api/v1/relay-plugins')
    if (seq !== relaySeq) return
    const it = ((r && r.items) || []).find((x) => x.id === id.value) || null
    relayState.item = it
  } catch (e) {
    if (seq === relaySeq) relayState.item = null
  }
}

async function loadRelaySchema() {
  if (kind.value !== 'relay' || !relayState.item) {
    relayState.schema = null
    return
  }
  const seq = ++relaySchemaSeq
  relayState.schemaLoading = true
  try {
    const r = await Api.get('/api/v1/relay-plugins/' + encodeURIComponent(id.value) + '/schema')
    if (seq !== relaySchemaSeq) return
    relayState.schema = r || null
    const nav = (r && r.schema && Array.isArray(r.schema.nav)) ? r.schema.nav : []
    relayState.cat = (nav[0] && nav[0].id) || ''
  } catch (e) {
    if (seq === relaySchemaSeq) relayState.schema = null
  } finally {
    if (seq === relaySchemaSeq) relayState.schemaLoading = false
  }
}

async function reloadRelay() {
  await loadRelay()
  await loadRelaySchema()
}

async function onRelayLoaded() {
  await loadRelay()
}

async function installRelay(v) {
  if (!v) return
  const ver = v.version || ''
  const arch = v.arch || ''
  try {
    await ElMessageBox.confirm('把 ' + id.value + ' ' + ver + ' (' + arch + ') 安装到当前 relay？',
      '安装到本 relay', { type: 'warning' })
  } catch (e) {
    return
  }
  relayBusy.value = true
  try {
    await Api.post('/api/v1/relay-plugins/install', { id: id.value, version: ver, arch })
    ElMessage.success('已安装到本 relay')
    await reloadRelay()
  } catch (e) {
    ElMessage.error('安装失败：' + (e.message || e))
  } finally {
    relayBusy.value = false
  }
}

async function relayAction(action) {
  if (action === 'unload') {
    try {
      await ElMessageBox.confirm('卸载 ' + id.value + '？插件会从内存里卸载，下次调用按需重新加载。',
        '卸载', { type: 'warning' })
    } catch (e) {
      return
    }
  }
  relayBusy.value = true
  try {
    await Api.post('/api/v1/relay-plugins/' + encodeURIComponent(id.value) + '/action', { action })
    const label = { load: '已加载', unload: '已卸载', reload: '已重载', rollback: '已回滚' }[action] || '操作完成'
    ElMessage.success(label)
    await reloadRelay()
  } catch (e) {
    ElMessage.error('操作失败：' + (e.message || e))
  } finally {
    relayBusy.value = false
  }
}

async function removeRelay() {
  try {
    await ElMessageBox.confirm('从本 relay 移除 ' + id.value + ' 的全部版本？', '移除插件',
      { type: 'warning' })
  } catch (e) {
    return
  }
  relayBusy.value = true
  try {
    await Api.post('/api/v1/relay-plugins/' + encodeURIComponent(id.value) + '/action', { action: 'remove' })
    ElMessage.success('已移除')
    relayState.schema = null
    await loadRelay()
  } catch (e) {
    ElMessage.error('移除失败：' + (e.message || e))
  } finally {
    relayBusy.value = false
  }
}

async function compareDevices() {
  cmp.busy = true
  try {
    const [ag, dv] = await Promise.all([
      Api.get('/api/v1/agents').catch(() => []),
      Api.get('/api/v1/devices').catch(() => []),
    ])
    const by = new Map()
    for (const d of dv || []) by.set(d.devid, { devid: d.devid, online: d.online === true })
    // /api/v1/agents 同时列出断线不久的设备（online:false），不能一律当在线
    for (const a of ag || []) by.set(a.devid, { devid: a.devid, online: a.online !== false })
    const rows = Array.from(by.values()).sort((a, b) => (a.devid < b.devid ? -1 : 1))
      .map((d) => ({ ...d, cur: '', state: d.online ? '读取失败' : '离线' }))
    // 只问在线设备；离线/不支持插件的设备不需要发请求
    await Promise.all(rows.filter((r) => r.online).map(async (row) => {
      try {
        const r = await Api.post('/api/v1/agents/' + encodeURIComponent(row.devid) + '/plugin',
          { op: 'plugin_list' })
        const hit = ((r && r.data && r.data.items) || []).find((x) => x.id === id.value)
        if (!hit) { row.state = '未安装'; return }
        row.cur = hit.active_version || hit.version || ''
        row.cur && hit.arch && (row.arch = hit.arch)
        row.state = stateOf(row.cur)
      } catch (e) {
        row.state = '读取失败'
      }
    }))
    cmp.rows = rows
    const n = (s) => rows.filter((r) => r.state === s).length
    cmp.summary = `共 ${rows.length} 台 · 已是最新 ${n('已是最新')} · 可升级 ${n('可升级')}` +
      ` · 未安装 ${n('未安装')} · 离线 ${n('离线')}` +
      (n('读取失败') ? ` · 读取失败 ${n('读取失败')}` : '')
    cmp.open = true
  } finally {
    cmp.busy = false
  }
}

function onDeployed(ev) {
  if (ev && ev.batchId) tab.value = 'jobs'
  loadJobs()
}

async function removeVer(v) {
  try {
    await ElMessageBox.confirm(`删除 ${id.value} ${v.version} (${v.arch})？仓库里的包会被移除。`, '删除版本',
      { type: 'warning' })
  } catch (e) {
    return
  }
  try {
    await Api.del(baseApi.value +
      '?version=' + encodeURIComponent(v.version) + '&arch=' + encodeURIComponent(v.arch))
    ElMessage.success('已删除')
    await load()
  } catch (e) {
    ElMessage.error('删除失败：' + (e.message || e))
  }
}

function onVerAction(cmd, v) {
  if (cmd === 'doc') return openDoc(v)
  if (cmd === 'download') return download(v)
  if (cmd === 'deploy') return deploy(v)
  if (cmd === 'install') return installRelay(v)
  if (cmd === 'copy') return copyInstallCmd(v)
  if (cmd === 'remove') return removeVer(v)
}

function openDevicePlugin(row) {
  if (!row || !row.devid || !row.plugin) return
  router.push({ path: '/agents/' + encodeURIComponent(row.devid),
    query: { tab: 'plugins', plugin: row.plugin } })
}

async function retryJob(row) {
  try {
    const r = await Api.post('/api/v1/plugins/deploy', {
      action: row.action, id: id.value, version: row.version || '', arch: row.arch || '',
      devids: [row.devid],
    })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '提交失败')
    ElMessage.success('已重试 1 台')
    await loadJobs()
  } catch (e) {
    ElMessage.error('重试失败：' + (e.message || e))
  }
}

function onJobAction(cmd, row) {
  if (cmd === 'open') return openDevicePlugin(row)
  if (cmd === 'retry') return retryJob(row)
}

// 切到「说明」页签才取文档：列表打开详情时不该顺带拉一份 Markdown
watch(tab, (t) => {
  if (t === 'doc' && !doc.text) loadDoc()
  if (t === 'jobs' && kind.value === 'agent') loadJobs()
  if (t === 'relay' && kind.value === 'relay') reloadRelay()
})

// 列表页用 ?tab= 深链到某个页签（免费版本 / 说明 / 部署记录 / 概览 / 评分 / 相似）
const DETAIL_TABS = ['ver', 'doc', 'jobs', 'overview', 'reviews', 'similar', 'relay', 'guide']
watch(() => route.query.tab, (t) => {
  if (t && DETAIL_TABS.includes(String(t))) tab.value = String(t)
})

async function loadCurrent() {
  const rawKind = String(route.params.kind || '')
  if (!KIND_NAMES.includes(rawKind)) {
    ElMessage.warning('插件类型只能是 agent / relay / client')
    router.replace({ path: '/plugins' })
    return
  }
  docVer.value = ''
  doc.text = ''
  cmp.open = false
  relayState.item = null
  relayState.schema = null
  if (route.query.tab && DETAIL_TABS.includes(String(route.query.tab))) {
    tab.value = String(route.query.tab)
  }
  await load()
  if (tab.value === 'doc') loadDoc()
  if (tab.value === 'jobs' && kind.value === 'agent') loadJobs()
}

watch(() => [route.params.kind, route.params.id], () => {
  if (route.path.startsWith('/plugins/')) loadCurrent()
})

onMounted(() => {
  loadTaxonomy()
  loadCurrent()
})
</script>

<style scoped>
.panel-head { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
.pd-head { align-items: flex-start; gap: 8px 10px; margin-bottom: 10px; }
.panel-head h2 { margin: 0; font-size: 17px; font-weight: 650; line-height: 1.35; }
.panel-head .back { padding-left: 0; height: 32px; }
.pd-title { min-width: 0; display: flex; flex-direction: column; gap: 3px; }
.pd-identity { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.pd-actions { display: flex; align-items: center; justify-content: flex-end; gap: 8px; flex-wrap: wrap; }
.spacer { flex: 1; }
.pd-id { font-family: var(--el-font-family-mono, monospace); }
.pd-top { min-width: 0; }
.pd-desc { margin: 0 0 8px; color: var(--el-text-color-secondary); line-height: 1.55; }
.pd-meta {
  display: flex; align-items: center; flex-wrap: wrap; gap: 8px;
  margin-bottom: 10px; font-size: 12px;
}
.pd-meta .mono { font-family: var(--el-font-family-mono, monospace); }
.pd-summary {
  display: flex;
  flex-direction: column;
  gap: 8px;
  margin: 0 0 12px;
  padding: 10px 12px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
  font-size: 12px;
}
.pd-summary-main,
.pd-tags { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.pd-divider { width: 1px; height: 12px; background: var(--el-border-color); margin: 0 2px; }
.pd-pub { display: inline-flex; align-items: center; gap: 4px; }
.pd-rating { display: inline-flex; align-items: center; gap: 4px; }
.pd-tabs { margin-top: 0; }
.pd-overview { margin-bottom: 12px; }
.pd-ml { margin-left: 6px; }
.pd-tag { margin-right: 4px; margin-bottom: 2px; }
.pd-rec { margin-bottom: 12px; }
.pd-sec-title { font-weight: 500; margin: 10px 0 6px; }
.pd-sim-name { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; font-weight: 500; }
.small { font-size: 12px; }
.pd-table { width: 100%; }
.pd-table { width: 100%; }
.pd-latest { margin-left: 6px; }
.pd-doc-bar,
.pd-ver-bar,
.pd-jobs-bar,
.pd-relay-bar {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  margin-bottom: 10px;
  padding: 9px 12px;
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  background: var(--el-fill-color-light);
}
.pd-doc-bar .muted,
.pd-ver-bar .muted,
.pd-jobs-bar .muted,
.pd-relay-bar .muted { font-size: 12px; }
.pd-relay-bar .mono { font-family: var(--el-font-family-mono, monospace); }
.w200 { width: 200px; }
.pd-arch { width: 132px; }
.pd-cmp-bar { display: flex; align-items: center; gap: 8px; margin-bottom: 8px; font-size: 12px; }
.pd-badge { margin-left: 6px; }
.pd-cell-sub { margin-top: 4px; display: flex; flex-direction: column; gap: 2px; }
.pd-cell-line { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; font-size: 12px; }
.pd-cell-desc { font-size: 12px; color: var(--el-text-color-secondary); }
.pd-cell-err { margin-top: 4px; font-size: 12px; color: var(--el-color-danger); word-break: break-all; }
.pd-alert { margin-bottom: 10px; }
.pd-cats { margin-bottom: 10px; }
.pd-guide { margin-top: 4px; }
.pd-cmd-row { display: flex; align-items: flex-start; gap: 8px; }
.pd-cmd { flex: 1; white-space: pre-wrap; word-break: break-all; font-size: 12px; }
.pd-cmd-tip { margin-top: 4px; font-size: 12px; }
.pd-desc-block { margin-top: 4px; }
@media (max-width: 599px) {
  .pd-head { gap: 6px; row-gap: 8px; }
  .panel-head h2 { font-size: 15px; }
  .pd-actions { width: 100%; justify-content: flex-start; }
  .pd-actions :deep(.el-button) { margin-left: 0; }
  .pd-summary { padding: 9px 10px; }
  .pd-divider { display: none; }
  .pd-doc-bar .w200 { width: 100%; }
}
</style>
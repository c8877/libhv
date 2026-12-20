<template>
  <div>
    <div class="dev-sticky">
      <div class="panel dev-head">
        <div class="dh-top">
          <el-button v-if="!isLocal" class="back" text @click="goBack">
            <el-icon><ArrowLeft /></el-icon>返回
          </el-button>
          <h2 :title="devid">{{ devid }}</h2>
          <el-tag :type="isOnline ? 'success' : 'info'" size="small" effect="plain">
            {{ isOnline ? '在线' : '离线' }}
          </el-tag>
          <el-tag v-if="agentVersion" class="ver-tag" size="small" effect="plain">v{{ agentVersion }}</el-tag>
          <el-tag v-else-if="detail && detail.version" class="ver-tag" size="small" effect="plain">
            v{{ detail.version }}
          </el-tag>
          <span class="spacer" />
          <template v-if="!isPhone">
            <el-switch v-model="auto" active-text="自动刷新" @change="onAutoChange" />
            <el-select v-model="period" class="period" @change="onAutoChange">
              <el-option v-for="p in [5, 10, 30]" :key="p" :label="p + 's'" :value="p" />
            </el-select>
            <el-button :loading="loading" @click="loadAll({ notify: true })">刷新</el-button>
            <el-dropdown trigger="click" @command="onHeadCmd">
              <el-button>更多<el-icon class="el-icon--right"><MoreFilled /></el-icon></el-button>
              <template #dropdown>
                <el-dropdown-menu>
                  <el-dropdown-item command="export">导出 JSON</el-dropdown-item>
                  <el-dropdown-item command="diag" :disabled="!can('device.diag')">下载诊断包</el-dropdown-item>
                  <el-dropdown-item divided command="reboot" :disabled="!canPower('reboot')">重启设备</el-dropdown-item>
                  <el-dropdown-item command="poweroff" :disabled="!canPower('poweroff')">关机</el-dropdown-item>
                </el-dropdown-menu>
              </template>
            </el-dropdown>
          </template>
          <template v-else>
            <el-button text circle :loading="loading" aria-label="刷新" @click="loadAll({ notify: true })">
              <el-icon><Refresh /></el-icon>
            </el-button>
            <el-dropdown trigger="click" @command="onHeadCmd">
              <el-button text circle aria-label="更多操作">
                <el-icon><MoreFilled /></el-icon>
              </el-button>
              <template #dropdown>
                <el-dropdown-menu>
                  <el-dropdown-item command="refresh">刷新数据</el-dropdown-item>
                  <el-dropdown-item command="auto">{{ auto ? '关闭自动刷新' : '开启自动刷新' }}</el-dropdown-item>
                  <el-dropdown-item v-for="p in [5, 10, 30]" :key="'p' + p" :command="'period-' + p">
                    {{ p }} 秒自动刷新
                  </el-dropdown-item>
                  <el-dropdown-item command="diag" :disabled="!can('device.diag')">下载诊断包</el-dropdown-item>
                  <el-dropdown-item divided command="export">导出 JSON</el-dropdown-item>
                  <el-dropdown-item divided command="reboot" :disabled="!canPower('reboot')">重启设备</el-dropdown-item>
                  <el-dropdown-item command="poweroff" :disabled="!canPower('poweroff')">关机</el-dropdown-item>
                </el-dropdown-menu>
              </template>
            </el-dropdown>
          </template>
        </div>
        <div v-if="detail && !isLocal" class="dh-meta">
          <span class="mono">{{ detail.remote_addr || '—' }}</span>
          <span>接入 {{ time(detail.connected_at_ms) }}</span>
          <span>在线 {{ onlineFor }}</span>
          <span>最近活跃 {{ agoText(detail.last_seen_ms) }}</span>
          <span class="mono">↓ {{ bytes(detail.bytes_in) }} · ↑ {{ bytes(detail.bytes_out) }}</span>
          <span v-if="sysTs" class="dh-ts">采集 {{ time(sysTs) }}</span>
        </div>
        <div v-else-if="isLocal && sysTs" class="dh-meta">
          <span class="mono">{{ sys && sys.machine ? sys.machine : '—' }}</span>
          <span v-if="sys && sys.kernel" class="mono">{{ sys.kernel }}</span>
          <span class="dh-ts">采集 {{ time(sysTs) }}</span>
        </div>
      </div>

      <el-alert v-if="!isLocal && fatalErr" class="offline-tip" type="error" :closable="false" show-icon
                :title="fatalErr" />
      <el-alert v-else-if="!isLocal && !isOnline" class="offline-tip" type="info" :closable="false" show-icon
                title="设备当前离线，这里展示最后一次上报的信息；重新上线后会自动恢复。" />
      <el-alert v-else-if="!isLocal && detail && detail.fp_mismatch_ms" class="offline-tip" type="error"
                :closable="false" show-icon
                :title="'最近一次设备签到指纹不匹配（' + detail.fp_mismatch_count + ' 次），设备已被拒绝；确认硬件变更后重新执行一键安装登记。'" />

      <!-- 手机：4 个高频页签 + 「更多」下拉。el-tabs 没有溢出菜单，横滑找末尾页签太累 -->
      <nav v-if="isPhone" class="dev-tabbar" aria-label="设备页签">
        <el-button v-for="t in phoneTabs" :key="t.name" class="dev-tab"
                   :class="{ on: mainTab === t.name }"
                   :aria-current="mainTab === t.name ? 'page' : null"
                   @click="switchMainTab(t.name)">{{ t.label }}</el-button>
        <el-dropdown class="dev-tab-more" trigger="click" @command="switchMainTab">
          <el-button class="dev-tab" :class="{ on: !!moreTab }"
                     :aria-current="moreTab ? 'page' : null"
                     :aria-label="moreTab ? '更多页签，当前 ' + moreTab.label : '更多页签'">
            {{ moreTab ? moreTab.label : '更多' }}
            <el-icon class="el-icon--right"><ArrowDown /></el-icon>
          </el-button>
          <template #dropdown>
            <el-dropdown-menu>
              <el-dropdown-item v-for="t in phoneMoreTabs" :key="t.name" :command="t.name"
                                :divided="t.sep">
                {{ t.label }}
              </el-dropdown-item>
            </el-dropdown-menu>
          </template>
        </el-dropdown>
      </nav>
      <el-tabs v-else class="dev-tabs" :model-value="mainTab" @tab-change="switchMainTab">
        <el-tab-pane v-for="t in mainTabs" :key="t.name" :name="t.name">
          <template #label>
            <span class="dev-tab-lbl" :class="{ sep: t.sep }" :title="t.label">
              <el-icon><component :is="t.icon" /></el-icon>
              <span>{{ t.label }}</span>
            </span>
          </template>
        </el-tab-pane>
      </el-tabs>
    </div>

    <!-- 深链指到没有权限的页签：说明缺哪个权限，而不是留一个空白页 -->
    <el-alert v-if="deniedTab" class="nav-denied" type="warning" :closable="false" show-icon
              :title="'当前账号没有「' + (TAB_PERM_LABEL[deniedTab] || deniedTab) + '」权限，请联系管理员在权限组里勾选'" />

    <!-- 概览 -->
    <div v-if="mainTab === 'overview'" class="ov-wrap">
      <!-- 先给结论再给数据：有问题时最多三条，点一下直接去处理；el-alert 承载提示样式 -->
      <div v-if="ovNotes.length" class="ov-notes">
        <el-alert v-for="n in ovNotes" :key="n.key" class="ov-note" :class="n.tone"
                  :type="noteAlertType(n.tone)" :closable="false" show-icon
                  tabindex="0" @click="n.go()" @keydown.enter="n.go()">
          <template #title>
            <span class="ov-note-title">{{ n.title }}</span>
          </template>
          <template #default>
            <span class="ov-note-row">
              <span class="ov-note-d">{{ n.detail }}</span>
              <span class="spacer" />
              <span class="ov-note-act">{{ n.label }} →</span>
            </span>
          </template>
        </el-alert>
      </div>

      <!-- Agent 版本与可更新信息：有新版本或正在升级时给一条可操作入口（el-alert） -->
      <el-alert v-if="!isLocal && agentUpgrade && (agentUpgrade.update_available || agentUpgradeActive)"
                class="agent-upbar" :class="{ busy: agentUpgradeActive }"
                :type="agentUpgradeActive ? 'success' : 'info'" :closable="false" show-icon>
        <template #title>
          <span class="agent-up-row">
            <span class="agent-up-txt">
              <template v-if="agentUpgradeActive">
                Agent 正在升级到 <b>v{{ (agentUpgradeTask && agentUpgradeTask.target_version) || agentUpgrade.latest }}</b>
                <span class="agent-up-sub">{{ upgradePhaseText(agentUpgradeTask) }}</span>
              </template>
              <template v-else>
                Agent 有可更新版本 <b>v{{ agentUpgrade.latest }}</b>
                <span class="agent-up-sub">当前 v{{ agentUpgrade.version || '未知' }}{{ agentUpgrade.arch ? ' · ' + agentUpgrade.arch : '' }}{{ agentUpgrade.variant ? '/' + agentUpgrade.variant : '' }}</span>
              </template>
            </span>
            <span class="spacer" />
            <template v-if="!agentUpgradeActive">
              <span v-if="!canUpgrade" class="agent-up-hint">需要「分发」写权限</span>
              <span v-else-if="!agentUpgrade.online" class="agent-up-hint">设备离线，暂不能升级</span>
              <span v-else-if="!agentUpgrade.ota_enabled" class="agent-up-hint">设备未开启 OTA 升级</span>
              <el-button v-else type="primary" size="small" @click.stop="openUpgradeDialog">升级到 v{{ agentUpgrade.latest }}</el-button>
            </template>
            <el-tag v-else type="success" effect="plain" size="small">{{ upgradePhaseText(agentUpgradeTask) }}</el-tag>
          </span>
        </template>
      </el-alert>

      <el-row :gutter="12" class="ov-kpis">
        <el-col :xs="12" :sm="6">
          <el-card shadow="never" class="ov-kpi">
            <div class="ov-k-head"><span>CPU</span><span class="ov-sub">{{ sys && sys.cpu_count ? sys.cpu_count + ' 核' : '—' }}</span></div>
            <el-statistic class="ov-k-stat" :value="ovCpuText">
              <template #suffix><span class="ov-k-unit">%</span></template>
            </el-statistic>
            <el-progress class="ov-bar" :percentage="ovCpuPct" :stroke-width="6" :show-text="false" />
          </el-card>
        </el-col>
        <el-col :xs="12" :sm="6">
          <el-card shadow="never" class="ov-kpi">
            <div class="ov-k-head"><span>内存</span><span class="ov-sub">{{ ovMemText }}</span></div>
            <el-statistic class="ov-k-stat" :value="ovMemPct">
              <template #suffix><span class="ov-k-unit">%</span></template>
            </el-statistic>
            <el-progress class="ov-bar" :percentage="ovMemPct" :stroke-width="6" :show-text="false" />
          </el-card>
        </el-col>
        <el-col :xs="12" :sm="6">
          <el-card shadow="never" class="ov-kpi">
            <div class="ov-k-head"><span>负载</span><span class="ov-sub">1 / 5 / 15 分钟</span></div>
            <el-statistic class="ov-k-stat ov-k-sm" :value="ovLoadText" :value-style="monoNumStyle" />
            <div class="ov-sub ov-k-foot">{{ ovProcText }}</div>
          </el-card>
        </el-col>
        <el-col :xs="12" :sm="6">
          <el-card shadow="never" class="ov-kpi">
            <div class="ov-k-head"><span>网络</span><span class="ov-sub">{{ ovNicText }}</span></div>
            <el-statistic class="ov-k-stat ov-k-sm" :value="'↓ ' + ovNetRx + ' · ↑ ' + ovNetTx" :value-style="monoNumStyle" />
            <div class="ov-sub ov-k-foot">累计流量</div>
          </el-card>
        </el-col>
      </el-row>

      <div class="ov-grid">
        <el-card shadow="never" class="ov-card">
          <div class="ov-head">
            <span class="ov-title">资源趋势</span>
            <span class="ov-legend"><i class="ov-dot cpu" />CPU {{ ovCpuText }}%<i class="ov-dot mem" />内存 {{ ovMemPct }}%</span>
            <span class="spacer" />
            <el-button link type="primary" size="small" @click="openPluginView('sysinfo-metrics')">查看监控 →</el-button>
          </div>
          <div v-if="ovCpuPath || ovMemPath" class="ov-spark">
            <svg viewBox="0 0 600 120" preserveAspectRatio="none" role="img" aria-label="CPU 与内存趋势">
              <line x1="0" y1="10" x2="600" y2="10" class="ov-grid-line" />
              <line x1="0" y1="60" x2="600" y2="60" class="ov-grid-line" />
              <line x1="0" y1="110" x2="600" y2="110" class="ov-grid-line" />
              <polyline v-if="ovMemPath" :points="ovMemPath" class="ov-line mem" />
              <polyline v-if="ovCpuPath" :points="ovCpuPath" class="ov-line cpu" />
            </svg>
            <div class="ov-dir muted">左旧右新</div>
          </div>
          <div v-else class="ov-empty ov-wait">等待采样数据…</div>
        </el-card>

        <el-card shadow="never" class="ov-card">
          <div class="ov-head">
            <span class="ov-title">存储</span>
            <span class="spacer" />
            <span class="ov-sub">{{ disks.length }} 个挂载点</span>
            <el-button link type="primary" size="small" @click="openPluginView('sysinfo-storage')">全部 →</el-button>
          </div>
          <div v-for="d in ovDisks" :key="d.mount" class="ov-disk">
            <div class="ov-disk-top">
              <span class="mono">{{ d.mount }}</span>
              <span class="ov-sub">{{ d.used }} / {{ d.total }} {{ d.unit }}</span>
              <span class="ov-pct" :class="diskTone(d.pct)">{{ d.pct }}%</span>
            </div>
            <el-progress :percentage="d.pct" :stroke-width="4" :show-text="false" :color="diskColor(d.pct)" />
          </div>
          <div v-if="!ovDisks.length" class="ov-empty">无挂载点</div>
        </el-card>
      </div>

      <el-card shadow="never" class="ov-card sys-card">
        <div class="ov-head">
          <span class="ov-title">系统信息</span>
          <span class="ov-sub">硬件与接入身份</span>
          <span class="spacer" />
          <el-button v-if="sys" link type="primary" size="small" title="复制整机信息，便于贴进工单"
                     @click="copySysInfo">复制</el-button>
        </div>
        <template v-if="sys">
          <div class="sys-sec first">硬件</div>
          <el-descriptions class="ov-kv" :column="sysCols" border size="small" :label-width="72">
            <el-descriptions-item label="架构">
              <span class="ov-val">{{ sys.machine || '—' }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="内核">
              <span class="ov-val mono" :title="sys.kernel || ''">{{ sys.kernel || '—' }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="CPU">
              <span class="ov-val" :title="sys.cpu_model || ''">{{ sys.cpu_model || '—' }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="板卡">
              <span class="ov-val" :title="sys.board || ''">{{ sys.board || '—' }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="开机"><span class="ov-val">{{ upFor }}</span></el-descriptions-item>
            <el-descriptions-item label="温度">
              <span class="ov-val" :class="{ 'temp-hot': ovTempHot }">{{ ovTempText }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="闪存">
              <span class="ov-val" :class="ovDiskTone ? 'disk-' + ovDiskTone : ''" :title="ovDiskHealthText">{{ ovDiskHealthText }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="Agent">
              <span class="agent-ver-cell">
                <span>{{ agentUpgrade && agentUpgrade.version ? 'v' + agentUpgrade.version : (agentVersion ? 'v' + agentVersion : '—') }}</span>
                <el-tag v-if="agentUpgrade && agentUpgrade.auto_update" size="small" type="success" effect="plain" class="agent-up-tag">自动更新</el-tag>
                <el-tag v-if="agentUpgrade && agentUpgrade.update_available" size="small" type="warning" effect="plain" class="agent-up-tag">可更新 v{{ agentUpgrade.latest }}</el-tag>
                <el-button v-if="agentUpgrade && agentUpgrade.update_available && !agentUpgradeActive" link type="primary" size="small"
                           class="agent-up-btn" :disabled="!canUpgrade || !agentUpgrade.online || !agentUpgrade.ota_enabled"
                           @click="openUpgradeDialog">升级</el-button>
              </span>
            </el-descriptions-item>
          </el-descriptions>

          <div class="sys-blocks" :class="{ split: sys.mtls }">
            <div class="sys-block">
              <div class="sys-sec">接入与身份</div>
              <el-descriptions class="ov-kv" :column="sys.mtls ? 1 : sysCols" border size="small" :label-width="72">
                <el-descriptions-item label="mTLS">
                  <el-tag size="small" effect="plain" :type="sys.mtls ? 'success' : 'info'">{{ sys.mtls ? '已启用' : '未启用' }}</el-tag>
                </el-descriptions-item>
                <el-descriptions-item label="设备指纹">
                  <span v-if="fpHash" class="ov-val mono fp" :title="fpHash">{{ fpHash.slice(0, 20) }}…</span>
                  <span v-else class="ov-val muted">未登记</span>
                </el-descriptions-item>
                <el-descriptions-item label="绑定时间">
                  <span class="ov-val">{{ detail && detail.fp_bound_ms ? time(detail.fp_bound_ms) : '—' }}</span>
                </el-descriptions-item>
                <el-descriptions-item label="签到令牌">
                  <el-tag size="small" effect="plain" :type="fpBound ? 'success' : 'info'">{{ fpBound ? '已绑定' : '未启用' }}</el-tag>
                </el-descriptions-item>
              </el-descriptions>
            </div>
            <div v-if="sys.mtls" class="sys-block">
              <div class="sys-sec">证书</div>
              <el-descriptions class="ov-kv" :column="1" border size="small" :label-width="72">
                <el-descriptions-item label="证书">
                  <el-tag size="small" effect="plain" :type="sys.cert_valid ? 'success' : 'danger'">{{ sys.cert_valid ? '有效' : '已过期' }}</el-tag>
                </el-descriptions-item>
                <el-descriptions-item label="颁发给"><span class="mono">{{ sys.cert_subject || '—' }}</span></el-descriptions-item>
                <el-descriptions-item label="颁发者"><span class="mono">{{ sys.cert_issuer || '—' }}</span></el-descriptions-item>
              </el-descriptions>
            </div>
          </div>
          <div class="sys-foot">
            采集 {{ time(sysTs) }}<template v-if="sysCached"> · 缓存快照</template>
          </div>
        </template>
        <div v-else-if="sysErr" class="ov-empty">{{ sysErr }}</div>
        <div v-else class="ov-empty">读取中…</div>
      </el-card>
    <el-card shadow="never" class="ov-card ov-quick">
      <div class="ov-head">
        <span class="ov-title">常用操作</span>
        <span class="spacer" />
        <span class="ov-sub">按当前权限可用</span>
      </div>
      <div class="ov-acts">
        <!-- 这些入口都落到插件页，权限跟插件页签一致；没权限就不给按钮，别点进去一片空白 -->
        <el-button v-if="canPlugins" size="small" @click="openPluginView('sysop-host')">设备管理</el-button>
        <el-button v-if="canPlugins" size="small" @click="openPluginView('sysop-proc')">诊断</el-button>
        <el-button v-if="canPlugins" size="small" @click="openPluginView('sysop-dev', 'serial')">外设调试</el-button>
        <el-button v-if="canPlugins" size="small" @click="openPluginView('sysinfo-proc')">进程</el-button>
        <el-button v-if="canPlugins" size="small" @click="openPluginView('sysop-svc')">服务</el-button>
        <el-button size="small" :disabled="!can('device.diag')" @click="downloadDiag">诊断包</el-button>
        <el-button size="small" :disabled="!canPower('reboot')" @click="powerAction('reboot')">重启设备</el-button>
      </div>
    </el-card>
  </div>


    <div v-if="loadedTabs.feat" v-show="isFeatTab(mainTab)" class="panel feat-panel">
      <el-tabs :model-value="mainTab" class="feat-tabs hide-nav">
        <el-tab-pane label="文件" name="file" lazy>
          <FileManagerCard embedded :devid="devid" :sys="sys" :sys-empty="fatalErr" :can-edit="canFileEdit"
                           :path="filePath"
                           :editor-url="isLocal ? 'assets/cm-editor.js' : ''"
                           :ws-url="isLocal ? localWs('fs') : ''"
                           @path="onFilePath" />
        </el-tab-pane>
        <el-tab-pane v-if="isLocal || can('device.plugin.read')" label="插件" name="plugins" lazy>
          <PluginView :devid="devid" :is-local="isLocal" :plugin="pluginId" :group="pluginGroup"
                       :arch="(detail && detail.caps_arch) || ''" :online="isOnline"
                       :active="mainTab === 'plugins'"
                       :fs-sys="sys" :fs-empty="fatalErr" :fs-can-edit="canFileEdit"
                       :fs-ws-url="isLocal ? localWs('fs') : ''"
                       :fs-editor-url="isLocal ? 'assets/cm-editor.js' : ''"
                       @plugin="onPlugin" @group="onPluginGroup" @action="onPluginAction" />
        </el-tab-pane>
        <el-tab-pane label="能力" name="caps" lazy>
          <div v-if="sys" class="caps-rows">
            <el-descriptions :column="1" border size="small" class="caps-kv">
              <el-descriptions-item label="agent 版本">
                <span class="mono">{{ sys.version || '—' }}</span>
                <el-tag v-if="agentUpgrade && agentUpgrade.auto_update" size="small" type="success" effect="plain" class="agent-up-tag">自动更新</el-tag>
                <el-tag v-if="agentUpgrade && agentUpgrade.update_available" size="small" type="warning" effect="plain" class="agent-up-tag">可更新 v{{ agentUpgrade.latest }}</el-tag>
                <el-button v-if="agentUpgrade && agentUpgrade.update_available && !agentUpgradeActive" link type="primary" size="small"
                           class="agent-up-btn" :disabled="!canUpgrade || !agentUpgrade.online || !agentUpgrade.ota_enabled"
                           @click="openUpgradeDialog">升级</el-button>
              </el-descriptions-item>
              <el-descriptions-item label="启动参数">
                <code class="args">{{ sys.args || '—' }}</code>
              </el-descriptions-item>
              <el-descriptions-item label="运行时配置">
                <code class="mono">{{ sys.caps.config_file || '—' }}</code>
                <el-tag v-if="sys.caps.config_loaded" size="small" type="success" effect="plain" class="caps-cfg-tag">已从文件加载</el-tag>
                <el-tag v-else size="small" type="warning" effect="plain" class="caps-cfg-tag">使用命令行参数</el-tag>
                <span class="muted caps-cfg-ver">agent {{ sys.caps.version || '—' }}</span>
              </el-descriptions-item>
              <el-descriptions-item v-if="sys.caps.web_token && canSeeWebToken" label="本地页令牌">
                <span class="caps-token">
                  <code class="mono">{{ webTokenShown ? sys.caps.web_token : '••••••••••••' }}</code>
                  <el-button link size="small" @click="webTokenShown = !webTokenShown">
                    {{ webTokenShown ? '隐藏' : '显示' }}
                  </el-button>
                  <el-button link size="small" @click="copyWebToken">复制</el-button>
                  <span class="muted">本地页写操作与文件通道需要；对应设备文件 rtunnel-agent.web-token</span>
                </span>
              </el-descriptions-item>
              <el-descriptions-item v-for="g in capsGroups" :key="g.key" :label="g.label">
                <div class="caps-cap" :class="{ clickable: !isLocal }" :title="isLocal ? '' : '点击配置能力'"
                     :role="isLocal ? undefined : 'button'" :tabindex="isLocal ? undefined : 0"
                     @click="openCaps" @keydown.enter.prevent="openCaps" @keydown.space.prevent="openCaps">
                  <div v-for="it in g.items" :key="it.key" class="cap-item" :class="{ off: !it.on }">
                    <span class="cap-k">{{ it.label }}</span>
                    <span v-if="it.chips && it.chips.length" class="cap-tags">
                      <el-tag v-for="x in it.chips" :key="x" size="small" effect="plain">{{ x }}</el-tag>
                    </span>
                    <span v-else class="cap-v">
                      <i v-if="it.dot" class="cap-dot" :class="{ on: it.on }" />
                      <span :class="{ mono: it.mono }">{{ it.text }}</span>
                    </span>
                  </div>
                </div>
              </el-descriptions-item>
            </el-descriptions>
          </div>
          <el-skeleton v-else :rows="3" animated />

        </el-tab-pane>
      </el-tabs>
    </div>

    <!-- 能力配置抽屉：点击能力列表或运行时配置条打开，按用途分组，底部操作栏常驻 -->
    <el-drawer v-model="capsOpen" :size="isPhone ? '100%' : '680px'" class="caps-drawer"
               :before-close="closeCaps">
      <template #header>
        <div class="caps-dh">
          <div class="caps-dh-t">配置能力</div>
          <div class="caps-dh-m">
            <span class="mono">{{ devid }}</span>
            <span>agent {{ (sys && sys.version) || '—' }}</span>
            <code class="mono">{{ (sys && sys.caps && sys.caps.config_file) || '—' }}</code>
            <el-tag v-if="sys && sys.caps && sys.caps.config_loaded" size="small" type="success" effect="plain">已从文件加载</el-tag>
            <el-tag v-else size="small" type="warning" effect="plain">使用命令行参数</el-tag>
          </div>
        </div>
      </template>
      <el-form ref="capsFormRef" :model="capsForm" :rules="capsRules" class="caps-form"
               :label-width="isPhone ? 'auto' : '96px'" :label-position="isPhone ? 'top' : 'right'"
               @submit.prevent>
        <div class="caps-grid">
          <div class="caps-sec">
            <div class="caps-sec-head">
              <span class="caps-sec-t">访问与终端</span>
              <span class="caps-sec-d">端口转发与交互终端</span>
            </div>
            <el-form-item label="转发端口" prop="ports">
              <div class="vcontrol stacked">
                <DictChips v-if="dictOk" v-model="capsForm.ports" :options="portOptions"
                           :max="31" :can-edit="canCaps" kind="port"
                           :manage-to="can('dict.write') ? '/dicts' : ''"
                           placeholder="9000 或 8000-8010"
                           empty-hint="端口字典为空，可用「+ 自定义」添加"
                           @manage="router.push('/dicts')" />
                <el-input v-else v-model="portsRaw" size="small" :disabled="!canCaps"
                          placeholder="22, 8080, 8099" />
                <div class="vnote">最多 31 个；允许通过 relay 转发的 TCP 端口</div>
              </div>
            </el-form-item>
            <el-form-item label="允许 Shell">
              <div class="vcontrol stacked">
                <el-switch v-model="capsForm.shell" :disabled="!canCaps" />
                <span class="vnote">通过 relay 打开交互终端</span>
              </div>
            </el-form-item>
          </div>

          <div class="caps-sec">
            <div class="caps-sec-head">
              <span class="caps-sec-t">升级与更新</span>
              <span class="caps-sec-d">OTA 升级开关与自动更新检查</span>
            </div>
            <el-form-item label="OTA 升级">
              <div class="vcontrol stacked">
                <el-switch v-model="capsForm.ota" :disabled="!canOta" @change="onOtaToggle" />
                <span class="vnote">接收 relay 下发的升级包</span>
              </div>
            </el-form-item>
            <el-form-item v-if="supportsAutoUpdate" label="自动更新">
              <div class="vcontrol stacked">
                <el-switch v-model="capsForm.auto_update" :disabled="!canOta || !capsForm.ota" />
                <span class="vnote">上线/定时自检并向 relay 请求升级（需开启 OTA 升级）</span>
              </div>
            </el-form-item>
          </div>

          <div class="caps-sec">
            <div class="caps-sec-head">
              <span class="caps-sec-t">电源操作</span>
              <span class="caps-sec-d">执行时校验 root 密码</span>
            </div>
            <el-form-item label="允许重启">
              <div class="vcontrol">
                <el-switch v-model="capsForm.reboot" :disabled="!canCaps" />
              </div>
            </el-form-item>
            <el-form-item label="允许关机">
              <div class="vcontrol">
                <el-switch v-model="capsForm.poweroff" :disabled="!canCaps" />
              </div>
            </el-form-item>
          </div>

          <div class="caps-sec">
            <div class="caps-sec-head">
              <span class="caps-sec-t">文件与数据</span>
              <span class="caps-sec-d">文件管理范围与升级包目录</span>
            </div>
            <el-form-item label="数据目录">
              <div class="vcontrol stacked">
                <el-input v-model="capsForm.file_dir" size="small" :disabled="!canCaps" placeholder="/opt/data/files" />
                <div class="vnote">升级包存放目录；文件根目录留空时也用它</div>
              </div>
            </el-form-item>
            <el-form-item label="文件管理">
              <div class="vcontrol stacked">
                <el-switch v-model="capsForm.fs" :disabled="!canCaps" />
                <span class="vnote">浏览、上传与下载文件</span>
              </div>
            </el-form-item>
            <el-form-item label="允许写入">
              <div class="vcontrol stacked">
                <el-switch v-model="capsForm.fs_rw" :disabled="!canCaps || !capsForm.fs" />
                <span class="vnote">关闭后只读</span>
              </div>
            </el-form-item>
            <el-form-item label="文件根目录" prop="fs_root">
              <div class="vcontrol stacked">
                <el-input v-model="capsForm.fs_root" size="small" :disabled="!canCaps || !capsForm.fs"
                          placeholder="/opt/data/files" />
                <div class="vnote">必须是绝对路径，且不能包含 ..</div>
              </div>
            </el-form-item>
            <el-form-item label="单文件上限" prop="fs_max_mb">
              <div class="vcontrol">
                <el-input-number v-model="capsForm.fs_max_mb" :min="1" :max="10240"
                                 :disabled="!canCaps || !capsForm.fs" size="small" />
                <span class="vunit">MB</span>
              </div>
            </el-form-item>
          </div>

          <div class="caps-sec">
            <div class="caps-sec-head">
              <span class="caps-sec-t">串口白名单</span>
              <span class="caps-sec-d">客户端可直接访问的串口设备</span>
            </div>
            <el-form-item label="允许串口">
              <div class="vcontrol stacked tty-allow">
                <DictChips v-if="dictOk" v-model="capsForm.allow_tty" :options="ttyOptions"
                           :max="16" :can-edit="canTty" kind="tty"
                           :manage-to="can('dict.write') ? '/dicts' : ''"
                           placeholder="/dev/ttyS3"
                           empty-hint="串口字典为空，可用「+ 自定义」添加"
                           @manage="router.push('/dicts')" />
                <template v-else>
                  <el-tag v-for="(p, i) in capsForm.allow_tty" :key="p" size="small"
                          :closable="canTty" @close="removeAllowTty(i)">{{ p }}</el-tag>
                  <el-input v-if="allowTtyOpen" v-model="allowTtyInput" size="small" class="allow-input"
                            placeholder="/dev/ttyS2" @keyup.enter="addAllowTty" @blur="addAllowTty" />
                  <el-button v-else size="small" :disabled="!canTty" @click="allowTtyOpen = true">+ 添加</el-button>
                </template>
                <div class="vnote">客户端直接访问串口仅允许列出的设备路径</div>
              </div>
            </el-form-item>
          </div>
        </div>
      </el-form>
      <template #footer>
        <div class="form-actions caps-actions">
          <span v-if="!canEditCaps" class="muted">没有修改能力配置的权限</span>
          <span v-else-if="capsDirty" class="caps-dirty">有未保存的修改</span>
          <span v-else class="muted">保存后立即生效，并写入运行时配置文件</span>
          <span class="spacer" />
          <el-button size="small" :disabled="!capsDirty" @click="fillCapsFromSys()">重置</el-button>
          <el-button size="small" type="primary" :loading="capsSaving"
                     :disabled="!canEditCaps || !capsDirty" @click="saveCaps">保存并下发</el-button>
        </div>
      </template>
    </el-drawer>

    <!-- Agent 升级确认：写清版本变化与影响后再创建 OTA 任务 -->
    <el-dialog v-model="upgradeDlg.open" title="升级 Agent" width="560px" :close-on-click-modal="false">
      <div class="upg-head">
        <span class="upg-name">{{ devid }}</span>
        <span class="upg-id">{{ (agentUpgrade && agentUpgrade.arch) || '—' }}<template v-if="agentUpgrade && agentUpgrade.variant"> / {{ agentUpgrade.variant }}</template></span>
      </div>
      <el-descriptions :column="1" border size="small" class="upg-desc">
        <el-descriptions-item label="版本">
          <span class="upg-from">v{{ (agentUpgrade && agentUpgrade.version) || '未知' }}</span>
          <span class="upg-arrow">→</span>
          <el-tag size="small" type="primary" effect="dark">v{{ agentUpgrade && agentUpgrade.candidate && agentUpgrade.candidate.version }}</el-tag>
        </el-descriptions-item>
        <el-descriptions-item label="安装包">
          <span class="mono">{{ agentUpgrade && agentUpgrade.candidate && agentUpgrade.candidate.name }}</span>
          <span v-if="agentUpgrade && agentUpgrade.candidate" class="muted"> · {{ bytes(agentUpgrade.candidate.size, true) }}</span>
        </el-descriptions-item>
        <el-descriptions-item label="过程">
          从仓库推送到设备并校验 SHA256 → 写入空闲槽并切软链 → 重启后确认版本
        </el-descriptions-item>
      </el-descriptions>
      <el-alert type="warning" :closable="false" show-icon
                title="升级会重启 agent 进程，正在进行的隧道与终端会话会中断；失败时自动回滚到上一槽。" />
      <template #footer>
        <el-button @click="upgradeDlg.open = false">取消</el-button>
        <el-button type="primary" :loading="upgradeDlg.busy"
                   :disabled="!agentUpgrade || !agentUpgrade.online || !agentUpgrade.ota_enabled || !canUpgrade"
                   @click="doUpgrade">立即升级</el-button>
      </template>
    </el-dialog>

    <!-- 经设备接入新主机：由插件结果里的「接入」动作打开 -->
    <DeployHostDialog ref="deployDlg" :devid="devid" />
 </div>
</template>

<script setup>
import { computed, defineAsyncComponent, nextTick, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ArrowLeft, MoreFilled, Refresh } from '@element-plus/icons-vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { DEVICE_TABS, TAB_GROUPS, deviceNavQuery, readDeviceNav, sameNavQuery, tabLabel } from '@/shared/device-nav.js'
import { deviceNotes } from '@/shared/health.js'
import { lastValue, pullOverviewSeries, sparkPath } from '@/shared/metrics.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { NUM_ORDERS, TEXT_ORDERS } from '@/shared/tableSort.js'
import { ago, agoText, bytes, copyText, cssColor, downloadJson, duration, kbPair, kbText, nicLinkUp, time } from '@/shared/utils.js'
import { localWebToken } from '@/shared/web-token.js'
import { useVisiblePoll } from '@/shared/useVisiblePoll.js'
const FileManagerCard = defineAsyncComponent(() => import('@/components/FileManagerCard.vue'))

const DeployHostDialog = defineAsyncComponent(() => import('@/components/DeployHostDialog.vue'))
const PluginView = defineAsyncComponent(() => import('@/components/PluginView.vue'))
const AsyncState = defineAsyncComponent(() => import('@/components/AsyncState.vue'))
import DictChips from '@/components/DictChips.vue'
import { buildTtyOptions } from '@/shared/tty-options.js'

const props = defineProps({
  devid: { type: String, default: '' },
  // admin：经 relay 管理台；local：agent 内置本地页，API 由 src/local/api.js 适配
  mode: { type: String, default: 'admin' },
})

const route = useRoute()
const router = useRouter()
const { isPhone } = useBreakpoint()
const isLocal = computed(() => props.mode === 'local')
// 概览快捷入口与服务、诊断同属插件能力：本地页全开，管理台看 device.plugin.read
const devid = computed(() => props.devid || decodeURIComponent(route.params.devid || ''))
const agentBase = computed(() => '/api/v1/agents/' + encodeURIComponent(devid.value))

// 本地页可能挂在 relay 的 /device/<devid>/<port>/ 前缀下，WS 要带上同一前缀
function localWs(kind) {
  const base = location.pathname.replace(/\/?$/, '/')
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://'
  let url = proto + location.host + base + 'ws/' + kind
  const tok = localWebToken()
  if (tok) url += '?token=' + encodeURIComponent(tok)
  return url
}
const canFileEdit = computed(() => can('file.write'))
const canCaps = computed(() => can('device.caps.write'))
const canOta = computed(() => can('device.ota.write'))
const canTty = computed(() => can('device.tty.write'))
const canEditCaps = computed(() => canCaps.value || canOta.value || canTty.value)
// 创建 OTA 升级任务需要分发写权限（与 /api/v1/distributions 一致）
const canUpgrade = computed(() => !isLocal.value && can('dist.write'))
const supportsAutoUpdate = computed(() => !!(sys.value && sys.value.caps &&
  Object.prototype.hasOwnProperty.call(sys.value.caps, 'auto_update')))

const detail = ref(null)
// 详情接口 403/404 时页面拿不到任何设备数据：不能停在「正在读取设备能力…」上，
// 那看起来像设备慢，实际是没有权限（设备范围由权限组授予）或设备已被删。
const fatalErr = ref('')
// 本地页直连 agent，能打开就是在跑；管理台按详情接口的 online 判断
const isOnline = computed(() => (isLocal.value ? true : !detail.value || detail.value.online !== false))
// 管理台从详情拿指纹（含绑定时间），本地页从 SYSINFO 拿
const fpHash = computed(() => (detail.value && detail.value.fingerprint) ||
  (sys.value && sys.value.fingerprint) || '')
// 管理台以 device_creds 为准；本地页没有账号库，只能看 agent 自报的 dtk 状态。
// 设备离线时详情可能为空，此时退回缓存快照里 agent 自报的状态，别把「查不到」显示成「未启用」。
const fpBound = computed(() => {
  if (isLocal.value) return !!(sys.value && sys.value.fingerprint_bound)
  if (detail.value) return detail.value.dtk_id > 0
  return !!(sys.value && sys.value.fingerprint_bound)
})
const sys = ref(null)
// Agent 升级信息：当前版本、仓库匹配包与最近一次 OTA 任务（本地页没有管理能力）
const agentUpgrade = ref(null)
const upgradeDlg = reactive({ open: false, busy: false })
let upgradePollTimer = null
const UPGRADE_ACTIVE = ['scheduled', 'queued', 'running']
const agentUpgradeTask = computed(() => (agentUpgrade.value && agentUpgrade.value.task) || null)
const agentUpgradeActive = computed(() => !!(agentUpgrade.value && agentUpgrade.value.task_active))
function upgradePhaseText(t) {
  if (!t) return ''
  if (t.status === 'scheduled') return '等待调度'
  if (t.status === 'queued') return '排队中'
  if (t.status === 'running') {
    if (t.phase === 'verifying') return '校验版本'
    if (t.phase === 'installing') return '安装中'
    if (t.phase === 'confirming') return '等待重启确认'
    const size = Number(t.file_size) || 0
    const sent = Number(t.sent) || 0
    if (size > 0) return '推送中 ' + Math.min(100, Math.round(sent * 100 / size)) + '%'
    return '推送中'
  }
  return t.status || ''
}
function stopUpgradePoll() {
  if (upgradePollTimer) {
    clearTimeout(upgradePollTimer)
    upgradePollTimer = null
  }
}
function scheduleUpgradePoll() {
  stopUpgradePoll()
  if (!agentUpgrade.value || !agentUpgrade.value.task_active) return
  upgradePollTimer = setTimeout(() => { loadAgentUpgrade(true) }, 1500)
}
async function loadAgentUpgrade(silent) {
  if (isLocal.value || fatalErr.value) {
    agentUpgrade.value = null
    stopUpgradePoll()
    return
  }
  try {
    const prev = agentUpgrade.value
    const r = await Api.get(agentBase.value + '/upgrade')
    agentUpgrade.value = r || null
    if (prev && prev.task_active && r && !r.task_active) {
      const t = r.task || {}
      if (t.status === 'success') ElMessage.success('Agent 已升级到 v' + (t.target_version || r.version || ''))
      else if (t.status === 'canceled') ElMessage.warning('Agent 升级任务已取消')
      else if (['failed', 'timeout', 'unsupported'].includes(t.status)) {
        ElMessage.error('Agent 升级失败：' + (t.error || t.status))
      }
      await loadSysinfo(true)
      try { detail.value = await Api.get(agentBase.value) } catch (e) { /* 刷新详情失败不打扰 */ }
    }
    scheduleUpgradePoll()
  } catch (e) {
    if (!silent) { /* 升级信息读取失败不影响详情展示 */ }
    agentUpgrade.value = null
    stopUpgradePoll()
  }
}
function openUpgradeDialog() {
  if (!canUpgrade.value) {
    ElMessage.warning('需要「分发」写权限才能创建升级任务')
    return
  }
  if (!agentUpgrade.value || !agentUpgrade.value.candidate) return
  upgradeDlg.open = true
}
async function doUpgrade() {
  const u = agentUpgrade.value
  const c = u && u.candidate
  if (!u || !c) return
  upgradeDlg.busy = true
  try {
    const r = await Api.post('/api/v1/distributions', {
      kind: 'ota',
      file: c.path,
      version: c.version,
      devids: [devid.value],
      deadline_at_ms: Date.now() + 3600 * 1000,
      max_retries: 2,
      force: false,
    })
    if (r && r.tasks && r.conflicts && r.conflicts >= r.tasks.length) {
      ElMessage.warning('未创建升级任务：设备版本或任务状态冲突')
    } else if (r && r.skipped_offline) {
      ElMessage.warning('设备离线，未创建升级任务')
    } else {
      ElMessage.success('已创建升级任务，设备将重启到 v' + c.version)
    }
    upgradeDlg.open = false
    await loadAgentUpgrade(true)
  } catch (e) {
    ElMessage.error('创建升级任务失败：' + (e.message || e))
  } finally {
    upgradeDlg.busy = false
  }
}
const sysTs = ref(0)
const sysCached = ref(false)
const sysErr = ref('')
const nowTick = ref(Date.now())

const onlineFor = computed(() => {
  const t = Number(detail.value && detail.value.connected_at_ms) || 0
  return t ? duration(Math.max(0, nowTick.value - t)) : '—'
})

// 开机时长以 sysinfo 的 uptime_sec 为准；非缓存时按采集时间做少量外推
const upFor = computed(() => {
  if (!sys.value) return '—'
  const sec = Number(sys.value.uptime_sec) || 0
  if (!sec) return '—'
  const extra = sysCached.value || !sysTs.value ? 0 : Math.max(0, (nowTick.value - sysTs.value) / 1000)
  return duration((sec + extra) * 1000)
})

const agentVersion = computed(() => (sys.value && sys.value.caps && sys.value.caps.version) || '')

function goBack() {
  if (isLocal.value) return
  // 上一页就是设备列表时退回，保留列表的滚动/筛选；否则（例如从搜索/分享链接进来，
  // 或刚才在页内切过 tab）直接去列表，避免「返回」只在页签之间来回跳
  const back = String((router.options.history.state || {}).back || '')
  if (/\/agents(\?|$)/.test(back)) router.back()
  else router.push('/agents')
}
const loading = ref(false)
const auto = ref(false)
const period = ref(10)
let sysFull = false


// 页签表与命令面板共用 src/shared/device-nav.js，加页签只需改那一处。
// 每个页签带上它所属分组的首项标记，用来在页签栏画分组分隔线。
const GROUP_OF = {}
TAB_GROUPS.forEach((g) => g.items.forEach((n, i) => { GROUP_OF[n] = { key: g.key, first: i === 0 } }))
const MAIN_TABS = DEVICE_TABS.map((t) => ({
  ...t,
  group: (GROUP_OF[t.name] && GROUP_OF[t.name].key) || '',
  sep: !!(GROUP_OF[t.name] && GROUP_OF[t.name].first && t.name !== 'overview'),
}))
// 页签的可见性必须和面板的 v-if 完全一致。曾经只有面板带权限判断、页签栏不判断，
// 结果没权限的账号能看到「网络 / 插件」页签，点进去一片空白，
// 看起来就像「功能没做出来」。
const canPlugins = computed(() => isLocal.value || can('device.plugin.read'))

const TAB_PERM = {
  plugins: () => isLocal.value || can('device.plugin.read'),
}
const TAB_PERM_LABEL = {
  plugins: '查看插件（device.plugin.read）',
}
function tabAllowed(name) {
  const f = TAB_PERM[name]
  return f ? f() : true
}
// 深链指到没有权限的页签时，落到概览并说明缺哪个权限，不要停在空白页
const deniedTab = ref('')
function clampTab(query) {
  const t = (typeof query.tab === 'string' && query.tab) || 'overview'
  // 纠正 URL 会再触发一次 syncNav，这里不能把提示清掉，否则用户什么也看不到
  if (tabAllowed(t)) return query
  deniedTab.value = t
  return deviceNavQuery({}, { tab: 'overview' }, { isLocal: isLocal.value })
}
const mainTabs = computed(() => MAIN_TABS.filter((t) => tabAllowed(t.name)))
// 手机上只平铺这四个，其余收进「更多」
const PHONE_QUICK_TABS = ['overview', 'file', 'plugins']
const phoneTabs = computed(() => PHONE_QUICK_TABS
  .map((name) => mainTabs.value.find((t) => t.name === name))
  .filter(Boolean))
const phoneMoreTabs = computed(() => mainTabs.value.filter((t) => !PHONE_QUICK_TABS.includes(t.name)))
const moreTab = computed(() => phoneMoreTabs.value.find((t) => t.name === mainTab.value) || null)
const nav0 = readDeviceNav(route.query, { isLocal: isLocal.value })
const mainTab = ref(nav0.tab)
const pluginId = ref(nav0.plugin)
// 概览入口直接落到对应插件；存储、进程、系统运维都不再有自己的页签
function openPluginView(id, group) {
  pluginId.value = id
  pluginGroup.value = group || ''
  navTo({ tab: 'plugins', plugin: id, group: group || '', sub: '' })
}

function onPlugin(id) {
  const v = id || ''
  if (v === pluginId.value) return
  pluginId.value = v
  pluginGroup.value = ''
  navTo({ plugin: v, group: '' })
}
const loadedTabs = reactive({ feat: false, net: false })
// 进程列表已并入 sysinfo-proc 插件；概览的负载/进程数只需要这份摘要
const procSummary = ref(null)

// 概览需要进程总数与负载；只取一页一条，不用把整张进程表拉下来
async function loadProcSummary() {
  if (!can('device.proc.read')) return
  try {
    const r = await Api.get(agentBase.value + '/procs?sort=cpu&dir=-1&page=1&page_size=1')
    if (r && r.summary) procSummary.value = r.summary
  } catch (e) { /* 概览不因为摘要缺失而报错 */ }
}
const capsSaving = ref(false)
const capsOpen = ref(false)
const capsFormRef = ref(null)
const capsBaseline = ref('')
const capsForm = reactive({
  ports: [], file_dir: '', shell: false, ota: false, auto_update: false, reboot: false, poweroff: false,
  allow_tty: [], fs: false, fs_root: '', fs_rw: false, fs_max_mb: 512,
})
const capsRules = {
  ports: [{
    trigger: 'change',
    validator: (_rule, _value, cb) => {
      if (!canCaps.value) return cb()
      let list = []
      if (dictOk.value) list = Array.from(new Set((capsForm.ports || []).map(Number)))
      else {
        const raw = portsRaw.value.trim()
        list = raw ? raw.split(/[,\s]+/).filter(Boolean).map(Number) : []
      }
      if (list.length > 31) return cb(new Error('转发端口最多 31 个'))
      if (list.some((x) => !Number.isInteger(x) || x <= 0 || x > 65535))
        return cb(new Error('端口必须是 1–65535 的整数'))
      return cb()
    },
  }],
  fs_root: [{
    trigger: 'blur',
    validator: (_rule, _value, cb) => {
      if (!canCaps.value || !capsForm.fs) return cb()
      const root = capsForm.fs_root.trim()
      if (!root || root[0] !== '/' || root.includes('..'))
        return cb(new Error('文件根目录必须是绝对路径，且不能包含 ..'))
      return cb()
    },
  }],
  fs_max_mb: [{
    trigger: 'change',
    validator: (_rule, _value, cb) => {
      if (!canCaps.value || !capsForm.fs) return cb()
      const maxMb = Number(capsForm.fs_max_mb)
      if (!Number.isInteger(maxMb) || maxMb < 1 || maxMb > 10240)
        return cb(new Error('单文件上限必须是 1–10240 MB 的整数'))
      return cb()
    },
  }],
}

// 没有字典读权限时退化成自由输入；portsRaw 只在该模式下使用
const dictOk = ref(true)
const dictLoading = ref(false)
const dictPorts = ref([])
const dictTtys = ref([])
const portsRaw = ref('')
const allowTtyOpen = ref(false)
const allowTtyInput = ref('')

const disks = computed(() => {
  const mounts = (sys.value && sys.value.mounts) || []
  return mounts.map((m) => {
    const total = Number(m.total_kb) || 0
    const used = Number(m.used_kb) || 0
    const avail = Number(m.avail_kb) || 0
    const pair = kbPair(used, total)
    const pct = total > 0 ? Math.min(100, Math.max(0, Math.round((used * 100) / total))) : 0
    return {
      mount: m.mount,
      fstype: m.fstype || '',
      pct,
      used: pair.used,
      total: pair.total,
      unit: pair.unit,
    }
  })
})
const nics = computed(() => (sys.value && sys.value.nics) || [])

const caps = computed(() => (sys.value && sys.value.caps) || {})
const webTokenShown = ref(false)
// 本地页令牌用于设备本地页写操作：只给有写权限的账号看，避免只读账号拿到设备写入口
const canSeeWebToken = computed(() => !isLocal.value && (canCaps.value || can('device.plugin.write')))
function copyWebToken() {
  const t = (sys.value && sys.value.caps && sys.value.caps.web_token) || ''
  if (t) copyText(t, '已复制本地页令牌')
}
// 能力按用途分类，页面用 el-descriptions 的每个分组行展示，点任意一行进抽屉配置
const capsGroups = computed(() => {
  const c = caps.value
  const ports = (Array.isArray(c.ports) ? c.ports : [])
    .map(Number).filter((x) => Number.isInteger(x) && x > 0 && x <= 65535)
  const ttys = Array.isArray(c.allow_tty) ? c.allow_tty : []
  const onOff = (label, key, onText = '允许') => ({
    key, label, dot: true, on: !!c[key], text: c[key] ? onText : '未开启',
  })
  const fsOn = !!c.fs
  return [
    {
      key: 'access', label: '访问与终端',
      items: [
        { key: 'ports', label: '转发端口', chips: ports.map((p) => 'TCP ' + p),
          on: ports.length > 0, text: '未配置' },
        onOff('Shell', 'shell'),
      ],
    },
    {
      key: 'update', label: '升级与更新',
      items: [
        onOff('OTA 升级', 'ota'),
        onOff('自动更新', 'auto_update', '开启'),
      ],
    },
    {
      key: 'power', label: '电源操作',
      items: [
        onOff('重启', 'reboot'),
        onOff('关机', 'poweroff'),
      ],
    },
    {
      key: 'files', label: '文件与数据',
      items: [
        { key: 'fs', label: '文件管理', dot: true, on: fsOn, mono: fsOn,
          text: fsOn ? (c.fs_root || '—') + (c.fs_rw ? '（读写）' : '（只读）') : '未开启' },
        { key: 'fs_max', label: '单文件上限', dot: fsOn, on: fsOn, mono: fsOn,
          text: fsOn ? (Number(c.fs_max_mb) || 512) + ' MB' : '—' },
      ],
    },
    {
      key: 'tty', label: '串口白名单',
      items: [
        { key: 'tty', label: '允许串口', chips: ttys.map((p) => String(p)),
          on: ttys.length > 0, text: '未配置' },
      ],
    },
    {
      key: 'security', label: '安全与平台',
      items: [
        onOff('SYSINFO', 'sysinfo'),
        { key: 'mtls', label: 'mTLS', dot: true, on: !!c.mtls,
          text: c.mtls ? '已启用' : '未启用' },
      ],
    },
  ]
})

// 端口字典 -> chips；区间按展开后的端口逐个计数，* 和超长区间不提供
const portOptions = computed(() => {
  const out = []
  for (const it of dictPorts.value) {
    const v = String(it.value || '').trim()
    if (!v || v === '*') continue
    let values = []
    const m = v.match(/^(\d+)\s*-\s*(\d+)$/)
    if (m) {
      const lo = Number(m[1])
      const hi = Number(m[2])
      if (!(lo >= 1 && hi <= 65535 && lo <= hi)) continue
      if (hi - lo + 1 > 31) continue
      for (let p = lo; p <= hi; p++) values.push(p)
    } else if (/^\d+$/.test(v)) {
      const p = Number(v)
      if (p < 1 || p > 65535) continue
      values = [p]
    } else {
      continue
    }
    out.push({
      key: 'p' + it.id,
      label: it.name || v,
      sub: values.length > 1 ? v + '（' + values.length + '）' : v,
      values,
      enabled: !!it.enabled,
    })
  }
  return out
})

// 串口白名单候选：字典 ∪ sysinfo 上报的设备串口
const ttyOptions = computed(() => buildTtyOptions(
  dictTtys.value, [], [], (sys.value && sys.value.serial) || [],
))

// 字典读不到（无权限/接口异常）时退回自由输入
async function loadDicts() {
  if (dictLoading.value) return
  dictLoading.value = true
  try {
    const [p, t] = await Promise.all([
      Api.get('/api/v1/permission/dicts?kind=ports&page=1&page_size=200'),
      Api.get('/api/v1/permission/dicts?kind=ttys&page=1&page_size=200'),
    ])
    dictPorts.value = (p && p.items) || []
    dictTtys.value = (t && t.items) || []
    dictOk.value = true
  } catch (e) {
    dictPorts.value = []
    dictTtys.value = []
    dictOk.value = false
  } finally {
    dictLoading.value = false
  }
}

const DISK_WARN = 70
const DISK_BAD = 85
// 概览提示/更新的类型映射与等宽数值样式（Element 组件负责展示，这里只给参数）
function noteAlertType(tone) {
  return tone === 'danger' ? 'error' : (tone === 'warn' ? 'warning' : 'info')
}
const monoNumStyle = { fontFamily: 'ui-monospace, SFMono-Regular, Menlo, monospace' }

function diskTone(p) {
  return p >= DISK_BAD ? 'bad' : p >= DISK_WARN ? 'warn' : ''
}
function diskColor(p) {
  const tone = diskTone(p)
  if (tone === 'bad') return cssColor('--chart-danger', '#e5534b')
  if (tone === 'warn') return cssColor('--chart-mem', '#f5a623')
  return cssColor('--chart-disk', '#3b82f6')
}

// ---------------------------------------------------------------- 概览
const ovCpuPct = computed(() => {
  const fromSeries = lastValue(devid.value, 'cpu')
  const raw = fromSeries != null ? fromSeries : Number(sys.value && sys.value.cpu_usage)
  const v = Number.isFinite(raw) ? Math.max(0, Math.min(100, raw)) : 0
  return Math.round(v * 10) / 10
})
const ovCpuText = computed(() => (Number.isInteger(ovCpuPct.value) ? String(ovCpuPct.value) : ovCpuPct.value.toFixed(1)))

const ovMemTotal = computed(() => Number(sys.value && sys.value.mem_total_kb) || 0)
const ovMemUsed = computed(() => {
  const s = sys.value || {}
  const total = Number(s.mem_total_kb) || 0
  const avail = Number(s.mem_available_kb) || 0
  return total ? Math.max(0, total - avail) : 0
})
const ovMemPct = computed(() => {
  const fromSeries = lastValue(devid.value, 'mem')
  const v = fromSeries != null
    ? fromSeries
    : (ovMemTotal.value ? (ovMemUsed.value / ovMemTotal.value) * 100 : 0)
  return Math.round(Math.max(0, Math.min(100, v)))
})
const ovMemText = computed(() => (ovMemTotal.value ? kbText(ovMemUsed.value) + ' / ' + kbText(ovMemTotal.value) : '—'))

const ovLoadText = computed(() => {
  const s = sys.value || {}
  const ps = procSummary.value
  const la = ps
    ? [ps.load1, ps.load5, ps.load15]
    : (Array.isArray(s.loadavg) && s.loadavg.length ? s.loadavg : [])
  if (!la.length) return '—'
  return la.slice(0, 3).map((x) => (Number(x) || 0).toFixed(2)).join(' / ')
})
const ovProcText = computed(() => {
  const s = procSummary.value
  return s ? `${s.total} 进程 · ${s.threads} 线程` : ''
})

// 概览的「需要注意」：判定在 shared/health.js，这里只把 action 映射成页签跳转
const ovNotes = computed(() => deviceNotes({
  disks: disks.value,
  memPct: ovMemPct.value,
  memText: ovMemText.value,
  cpuCount: Number(sys.value && sys.value.cpu_count) || 0,
  load1: Number((sys.value && sys.value.loadavg && sys.value.loadavg[0]) || 0),
  tempC: ovTempC.value,
  tempText: ovTempText.value,
  certValid: sys.value ? sys.value.cert_valid : null,
  diskHealth: ((sys.value && sys.value.disk_health) || [])[0] || null,
}).map((n) => ({
  ...n,
  label: n.action === 'storage' ? tabLabel('plugins') : tabLabel(n.action),
  // 存储页已并入插件；其余结论仍然跳到各自页签
  go: () => (n.action === 'storage' ? openPluginView('sysinfo-storage') : switchMainTab(n.action)),
})))

const sysCols = computed(() => (isPhone.value ? 1 : 2))
const ovNicText = computed(() => {
  const up = nics.value.filter((n) => nicLinkUp(n)).length
  return `${nics.value.length} 个 · ${up} 个已连接`
})

const ovTempC = computed(() => {
  const list = (sys.value && sys.value.temps) || []
  let max = null
  for (const t of list) {
    const v = Number(t.temp_c)
    if (Number.isFinite(v) && (max == null || v > max)) max = v
  }
  return max
})
const ovTempHot = computed(() => ovTempC.value != null && ovTempC.value >= 70)
const ovTempText = computed(() => (ovTempC.value == null ? '—' : ovTempC.value.toFixed(1) + ' °C'))
const ovDiskHealthText = computed(() => {
  const list = (sys.value && sys.value.disk_health) || []
  if (!list.length) return '—'
  const d = list[0]
  const life = d.life_mlc != null ? d.life_mlc : d.life_slc
  let text = d.device
  if (life != null) text += ` 寿命已用 ${life}%`
  else if (d.pre_eol_text) text += ` ${d.pre_eol_text}`
  // eMMC + SD 同时存在时只列第一个会漏掉另一块，标出总数
  if (list.length > 1) text += ` 等 ${list.length} 个`
  return text
})
// eMMC/SD 写穿是边缘设备最常见的硬故障：任意一块到 75% 提示、90% 标红
const ovDiskTone = computed(() => {
  const list = (sys.value && sys.value.disk_health) || []
  let tone = ''
  for (const d of list) {
    const life = d.life_mlc != null ? d.life_mlc : d.life_slc
    let t
    if (life != null) {
      const v = Number(life)
      t = v >= 90 ? 'bad' : v >= 75 ? 'warn' : ''
    } else {
      const eol = Number(d.pre_eol) || 0
      t = eol >= 3 ? 'bad' : eol >= 2 ? 'warn' : ''
    }
    if (t === 'bad') return 'bad'
    if (t === 'warn') tone = 'warn'
  }
  return tone
})

// 排障时经常要把整机信息贴进工单：一次复制走，不用逐项手抄
async function copySysInfo() {
  const s = sys.value
  if (!s) return
  const rows = [
    ['架构', s.machine || '—'],
    ['内核', s.kernel || '—'],
    ['CPU', s.cpu_model || '—'],
    ['板卡', s.board || '—'],
    ['开机', upFor.value],
    ['温度', ovTempText.value],
    ['闪存', ovDiskHealthText.value],
    ['mTLS', s.mtls ? '已启用' : '未启用'],
    ['设备指纹', fpHash.value || '未登记'],
    ['绑定时间', detail.value && detail.value.fp_bound_ms ? time(detail.value.fp_bound_ms) : '—'],
    ['签到令牌', fpBound.value ? '已绑定' : '未启用'],
    ['采集', time(sysTs.value)],
  ]
  const head = '设备 ' + devid.value + (agentVersion.value ? ' · agent ' + agentVersion.value : '')
  copyText([head].concat(rows.map(([k, v]) => k + '：' + v)).join('\n'), '系统信息已复制')
}
const ovNetRx = computed(() => bytes(nics.value.reduce((a, n) => a + (Number(n.rx_bytes) || 0), 0)))
const ovNetTx = computed(() => bytes(nics.value.reduce((a, n) => a + (Number(n.tx_bytes) || 0), 0)))

const ovDisks = computed(() => disks.value.slice().sort((a, b) => b.pct - a.pct).slice(0, 3))

const ovCpuPath = computed(() => sparkPath(devid.value, 'cpu'))
const ovMemPath = computed(() => sparkPath(devid.value, 'mem'))

// ---------------------------------------------------------------- 主 tab
function isFeatTab(name) {
  return name === 'file' || name === 'caps' || name === 'plugins'
}

function scrollPageTop() {
  const el = document.querySelector('.page')
  if (el && el.scrollTop > 0) el.scrollTo({ top: 0, behavior: 'smooth' })
}

function prepareTab(name) {
  if (isFeatTab(name)) loadedTabs.feat = true
}

function applyTab(name) {
  if (!tabAllowed(name)) name = 'overview'
  if (mainTab.value === name) return
  prepareTab(name)
  mainTab.value = name
  scrollPageTop()
  if (name === 'overview') {
    loadProcSummary()
    pullOverviewSeries(agentBase.value, devid.value)
    return
  }
  if (isFeatTab(name)) onFeatTab(name)
}

function afterInitialLoad(name) {
  if (!isFeatTab(name)) return
  if (name === 'caps') {
    if (sys.value) fillCapsFromSys()
    loadDicts()
  }
}

// 概览上的「设备管理 / 外设调试」直接落到对应插件。
// 页签、插件、插件内分组、子页和文件目录都写进 URL；前进/后退按层回退。
const pluginGroup = ref(nav0.group)
const filePath = ref(nav0.path)

// 所有导航状态只在 URL 里存一份：ref 只是它的镜像，写入后由路由 watcher 兜底同步。
function navTo(patch = {}, { replace = false } = {}) {
  const q = deviceNavQuery(route.query, {
    tab: mainTab.value,
    plugin: pluginId.value,
    group: pluginGroup.value,
    path: filePath.value,
    ...patch,
  }, { isLocal: isLocal.value })
  if (sameNavQuery(q, route.query)) return
  const go = replace ? router.replace : router.push
  go({ path: route.path, query: q }).catch(() => {})
}

function syncNav() {
  // 页内跳到非法/不可用的层级（本地页的 lan、拼错的 cat）也要纠正，
  // 否则地址栏显示的界面和实际看到的不是同一个
  const canonical = clampTab(deviceNavQuery(route.query, {}, { isLocal: isLocal.value }))
  if (!sameNavQuery(canonical, route.query)) {
    router.replace({ path: route.path, query: canonical }).catch(() => {})
    return
  }
  const n = readDeviceNav(route.query, { isLocal: isLocal.value })
  if (n.tab !== mainTab.value) applyTab(n.tab)
  pluginId.value = n.plugin
  pluginGroup.value = n.group
  // 离开文件页签时 URL 不再带 path，但管理器里的当前目录要保留，回来时还能落回原处
  if (n.tab === 'file') filePath.value = n.path
}

// 插件内分组的切换：只改 group，保留当前插件
// 插件结果里的「接入」：扫描插件只负责发现主机，登记与安装是 relay 的事
function onPluginAction(e) {
  if (!e) return
  if (e.name === 'deploy_host') {
    const p = e.params || {}
    deployDlg.value && deployDlg.value.show(String(p.host || ''), Number(p.port) || 22)
  }
}
const deployDlg = ref(null)

function onPluginGroup(g) {
  const v = g || ''
  if (v === pluginGroup.value) return
  pluginGroup.value = v
  navTo({ group: v })
}

function onFilePath(p) {
  const v = p || ''
  if (v === filePath.value) return
  filePath.value = v
  navTo({ path: v })
}

function switchMainTab(name) {
  if (mainTab.value === name) return
  if (!tabAllowed(name)) {
    deniedTab.value = name
    return
  }
  deniedTab.value = ''
  navTo({ tab: name, sub: '' })
}

function onHeadCmd(cmd) {
  if (cmd === 'refresh') {
    loadAll({ notify: true })
    return
  }
  if (cmd === 'export') {
    exportJson()
    return
  }
  if (cmd === 'diag') {
    downloadDiag()
    return
  }
  if (cmd === 'reboot' || cmd === 'poweroff') {
    powerAction(cmd)
    return
  }
  if (cmd === 'auto') {
    auto.value = !auto.value
    onAutoChange()
    return
  }
  if (String(cmd).indexOf('period-') === 0) {
    period.value = Number(String(cmd).slice(7)) || 10
    if (!auto.value) auto.value = true
    onAutoChange()
  }
}

async function downloadDiag() {
  if (!can('device.diag')) {
    ElMessage.warning('没有下载诊断包的权限')
    return
  }
  try {
    const resp = await fetch('/api/v1/agents/' + encodeURIComponent(devid.value) + '/diag', {
      credentials: 'same-origin',
    })
    if (!resp.ok) {
      const j = await resp.json().catch(() => ({}))
      throw new Error(j.error || 'HTTP ' + resp.status)
    }
    const blob = await resp.blob()
    const cd = resp.headers.get('Content-Disposition') || ''
    const m = /filename="([^"]+)"/.exec(cd)
    const a = document.createElement('a')  // ui-allow: 浏览器下载要临时 <a>，Element 没有对应组件
    a.href = URL.createObjectURL(blob)
    a.download = m ? m[1] : 'diag-' + devid.value + '.tar.gz'
    document.body.appendChild(a)
    a.click()
    a.remove()
    setTimeout(() => URL.revokeObjectURL(a.href), 5000)
    ElMessage.success('诊断包已下载')
  } catch (e) {
    ElMessage.error('下载失败：' + (e.message || e))
  }
}

function canPower(action) {
  if (!can('device.power')) return false
  const c = caps.value || {}
  return action === 'reboot' ? !!c.reboot : !!c.poweroff
}

async function powerAction(action) {
  if (!can('device.power')) {
    ElMessage.warning('没有电源操作权限')
    return
  }
  const label = action === 'reboot' ? '重启' : '关机'
  const tip = action === 'reboot'
    ? '设备会在约 1 秒后断开，随后自动重连。'
    : '关机后需要现场或远程上电才能恢复。'
  let password = ''
  try {
    const r = await ElMessageBox.prompt(
      `确定要${label}设备 ${devid.value} 吗？${tip}请输入设备 root 密码确认。`,
      `${label}设备`,
      {
        type: 'warning',
        confirmButtonText: label,
        cancelButtonText: '取消',
        inputType: 'password',
        inputPlaceholder: 'root 密码',
        inputValidator: (v) => (v && v.length ? true : '请输入 root 密码'),
      },
    )
    password = r.value
  } catch {
    return
  }
  try {
    const r = await Api.post(agentBase.value + '/power', { action, delay_ms: 1000, password })
    if (r && r.ok) ElMessage.success(`${label}指令已下发`)
    else ElMessage.error(`${label}失败：` + ((r && r.error) || '未知错误'))
  } catch (e) {
    ElMessage.error(`${label}失败：` + (e.message || e))
  }
}

function mergeSysinfo(p) {
  if (!p || !sys.value) return
  if (p.swap_free_kb != null) sys.value.swap_free_kb = p.swap_free_kb
  for (const k of ['cpu_usage', 'cpu_cores', 'loadavg', 'mem_available_kb']) {
    if (p[k] != null) sys.value[k] = p[k]
  }
  ;(p.mounts || []).forEach((pm) => {
    const m = (sys.value.mounts || []).find((x) => x.mount === pm.mount)
    if (!m) return
    if (pm.used_kb != null) m.used_kb = pm.used_kb
    if (pm.avail_kb != null) m.avail_kb = pm.avail_kb
  })
  ;(p.nics || []).forEach((pn) => {
    const n = (sys.value.nics || []).find((x) => x.name === pn.name)
    if (!n) return
    for (const k of ['ip', 'netmask', 'up', 'mac', 'mtu', 'speed_mbps', 'operstate', 'carrier',
                     'rx_bytes', 'tx_bytes', 'rx_errors', 'tx_errors', 'rx_dropped', 'tx_dropped']) {
      if (pn[k] != null) n[k] = pn[k]
    }
  })
  if (p.serial) sys.value.serial = p.serial
}

async function loadSysinfo(silent) {
  try {
    const hadSys = !!sys.value
    const mode = sysFull ? 'inc' : 'full'
    const r = await Api.get(agentBase.value + '/sysinfo?mode=' + mode)
    if (r.mode === 'inc') mergeSysinfo(r.sysinfo)
    else {
      sys.value = r.sysinfo
      sysFull = true
      // 先切到能力页、后拿到 sysinfo 时补填一次，避免表单留空
      if (!hadSys && mainTab.value === 'caps') fillCapsFromSys()
    }
    sysCached.value = !!r.cached
    sysTs.value = r.ts || 0
    sysErr.value = ''
  } catch (e) {
    if (!silent) sysErr.value = isOnline.value ? ('系统信息获取失败：' + e.message) : '设备离线，暂无可采集的数据'
  }
}

async function loadAll(opts = {}) {
  const { silent = false, notify = false } = opts
  if (!silent) loading.value = true
  nowTick.value = Date.now()
  try {
    detail.value = await Api.get(agentBase.value)
    fatalErr.value = ''
  } catch (e) {
    if (e && e.status === 403) fatalErr.value = '没有这台设备的权限：设备范围由权限组授予，联系管理员把自己加进对应的组。'
    else if (e && e.status === 404) fatalErr.value = '设备不存在或已被删除。'
    else fatalErr.value = '设备详情加载失败：' + (e && e.message ? e.message : e)
    if (!silent) ElMessage.error(fatalErr.value)
  }
  await loadSysinfo(silent)
  await loadAgentUpgrade(silent)
  if (mainTab.value === 'overview') loadProcSummary()
  nowTick.value = Date.now()
  if (mainTab.value === 'overview') await pullOverviewSeries(agentBase.value, devid.value, !silent)
  if (!silent) loading.value = false
  if (notify) ElMessage.success('已刷新')
}

function onFeatTab(name) {
  if (name !== 'caps') return
  if (sys.value) fillCapsFromSys()
  loadDicts()
}

function addAllowTty() {
  const v = allowTtyInput.value.trim()
  allowTtyOpen.value = false
  allowTtyInput.value = ''
  if (!v) return
  if (v[0] !== '/' || v.includes('..')) {
    ElMessage.error('串口路径必须以 / 开头且不能包含 ..')
    return
  }
  if (!capsForm.allow_tty.includes(v)) capsForm.allow_tty.push(v)
}

function removeAllowTty(i) {
  capsForm.allow_tty.splice(i, 1)
}

function openCaps() {
  if (isLocal.value) return
  if (sys.value) fillCapsFromSys()
  loadDicts()
  capsOpen.value = true
}

// 当前表单快照：和进入抽屉时的基线对比，提示未保存修改并控制按钮可用性
function capsSnapshot() {
  return JSON.stringify({
    ports: capsForm.ports.map(Number).slice().sort((a, b) => a - b),
    portsRaw: portsRaw.value.trim(),
    file_dir: capsForm.file_dir.trim(),
    shell: capsForm.shell,
    ota: capsForm.ota,
    auto_update: capsForm.auto_update,
    reboot: capsForm.reboot,
    poweroff: capsForm.poweroff,
    allow_tty: capsForm.allow_tty.slice(),
    fs: capsForm.fs,
    fs_root: capsForm.fs_root.trim(),
    fs_rw: capsForm.fs_rw,
    fs_max_mb: capsForm.fs_max_mb,
  })
}
const capsDirty = computed(() => capsBaseline.value !== '' && capsSnapshot() !== capsBaseline.value)

function onOtaToggle(v) {
  if (!v) capsForm.auto_update = false
}

// 有未保存修改时，关闭抽屉前确认，避免误点遮罩丢掉配置
function closeCaps(done) {
  if (capsSaving.value || !capsDirty.value) {
    done()
    return
  }
  ElMessageBox.confirm('有未保存的修改，关闭后不会生效。', '放弃修改？', {
    type: 'warning',
    confirmButtonText: '放弃修改',
    cancelButtonText: '继续编辑',
  }).then(() => done()).catch(() => {})
}

function fillCapsFromSys() {
  if (!sys.value) return
  const c = sys.value.caps || {}
  const ports = Array.isArray(c.ports)
    ? c.ports.map(Number).filter((x) => Number.isInteger(x) && x > 0 && x <= 65535)
    : []
  capsForm.ports = ports
  portsRaw.value = ports.join(', ')
  capsForm.file_dir = c.file_dir || ''
  capsForm.shell = !!c.shell
  capsForm.ota = !!c.ota
  capsForm.auto_update = !!c.auto_update
  capsForm.reboot = !!c.reboot
  capsForm.poweroff = !!c.poweroff
  capsForm.allow_tty = Array.isArray(c.allow_tty) ? c.allow_tty.slice() : []
  allowTtyOpen.value = false
  allowTtyInput.value = ''
  capsForm.fs = !!c.fs
  capsForm.fs_root = c.fs_root || c.file_dir || ''
  capsForm.fs_rw = !!c.fs_rw
  capsForm.fs_max_mb = Number(c.fs_max_mb) || 512
  capsBaseline.value = capsSnapshot()
}

async function saveCaps() {
  const valid = await capsFormRef.value.validate().catch(() => false)
  if (!valid) return
  let ports = []
  if (canCaps.value) {
    if (dictOk.value) {
      ports = Array.from(new Set(capsForm.ports.map(Number))).sort((a, b) => a - b)
    } else {
      const raw = portsRaw.value.trim()
      ports = raw ? raw.split(/[,\s]+/).filter(Boolean).map(Number) : []
    }
  }
  const body = {}
  if (canCaps.value) {
    body.ports = ports
    const dir = capsForm.file_dir.trim()
    if (dir) body.file_dir = dir
    body.shell = capsForm.shell
  }
  if (canOta.value) {
    body.ota = !!capsForm.ota
    if (supportsAutoUpdate.value) body.auto_update = !!capsForm.auto_update
  }
  if (canCaps.value) {
    body.reboot = !!capsForm.reboot
    body.poweroff = !!capsForm.poweroff
  }
  if (canTty.value) body.allow_tty = capsForm.allow_tty.slice()
  if (canCaps.value) {
    // 文件与服务能力只在有 device.caps.write 时提交（校验已在 el-form rules 中）
    if (capsForm.fs) {
      const root = capsForm.fs_root.trim()
      const maxMb = Number(capsForm.fs_max_mb)
      body.fs = true
      body.fs_root = root
      body.fs_rw = !!capsForm.fs_rw
      body.fs_max_mb = maxMb
    } else {
      body.fs = false
    }
  }
  if (!Object.keys(body).length) {
    ElMessage.warning('没有可提交的修改')
    return
  }
  capsSaving.value = true
  try {
    const r = await Api.put(agentBase.value + '/caps', body)
    const missed = []
    if (body.fs !== undefined &&
        !(r.fs === body.fs && (!body.fs || r.fs_root === body.fs_root))) missed.push('文件管理')
    if (body.ota !== undefined && r.ota !== body.ota) missed.push('OTA 开关')
    if (body.auto_update !== undefined && r.auto_update !== body.auto_update) missed.push('自动更新')
    if (body.reboot !== undefined && r.reboot !== body.reboot) missed.push('重启能力')
    if (body.poweroff !== undefined && r.poweroff !== body.poweroff) missed.push('关机能力')
    if (body.allow_tty !== undefined &&
        JSON.stringify(r.allow_tty) !== JSON.stringify(body.allow_tty)) missed.push('串口白名单')
    if (missed.length) ElMessage.warning('设备未应用：' + missed.join('、') + '，请重试')
    else if (r.persisted === false) ElMessage.warning('已生效，但未能写入配置文件，重启后会丢失')
    else ElMessage.success('能力已更新')
    // 能力位不在增量 sysinfo 里，强制拉一次全量，卡片/入口立即跟着变
    sysFull = false
    sysCached.value = false
    await loadAll({ silent: true })
    if (sys.value) fillCapsFromSys()
    capsOpen.value = false
  } catch (e) {
    ElMessage.error('失败：' + e.message)
  } finally {
    capsSaving.value = false
  }
}

function exportJson() {
  downloadJson(devid.value + '-detail.json', {
    detail: detail.value,
    sysinfo: sys.value,
    sysinfo_ts: sysTs.value,
  })
}

// 自动刷新只重拉设备快照；曲线由监控组件按自己的采样间隔更新
const poll = useVisiblePoll(() => loadAll({ silent: true }),
  () => Math.max(5, Number(period.value) || 10) * 1000,
  { autoStart: false, immediate: false })
function onAutoChange() {
  stopTimer()
  if (auto.value) poll.start()
}
function stopTimer() { poll.stop() }

async function init() {
  stopTimer()
  // 本地页没有管理台能力：把 URL 里不可用的页签/分组纠正掉，避免地址与实际界面不一致
  const canonical = clampTab(deviceNavQuery(route.query, {}, { isLocal: isLocal.value }))
  if (!sameNavQuery(canonical, route.query)) {
    router.replace({ path: route.path, query: canonical }).catch(() => {})
  }
  const start = readDeviceNav(route.query, { isLocal: isLocal.value })
  auto.value = false
  detail.value = null
  sys.value = null
  agentUpgrade.value = null
  upgradeDlg.open = false
  stopUpgradePoll()
  sysErr.value = ''
  sysCached.value = false
  sysFull = false
  mainTab.value = start.tab
  pluginId.value = start.plugin
  pluginGroup.value = start.group
  filePath.value = start.path
  loadedTabs.feat = false
  prepareTab(start.tab)
  procSummary.value = null
  await loadAll()
  // 加载期间 URL 可能被前进/后退改到别的 tab，以最新 URL 为准
  const current = readDeviceNav(route.query, { isLocal: isLocal.value })
  if (current.tab !== start.tab) applyTab(current.tab)
  else afterInitialLoad(start.tab)
  pluginId.value = current.plugin
  pluginGroup.value = current.group
  filePath.value = current.path
}

watch([() => route.params.devid, () => route.query.tab, () => route.query.cat,
  () => route.query.peri, () => route.query.sub, () => route.query.path,
  () => route.query.plugin, () => route.query.group],
([dev], [oldDev]) => {
  if (dev !== oldDev) {
    if (dev) init()
    return
  }
  syncNav()
})


onMounted(() => { init() })
onBeforeUnmount(() => { stopTimer(); stopUpgradePoll() })
</script>

<style scoped>
/* 手机页签：一行按钮 + 更多下拉 */
.dev-tabbar {
  display: flex;
  align-items: center;
  gap: 2px;
  margin-bottom: 12px;
  padding: 5px 6px;
  background: var(--el-bg-color);
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 10px;
  box-shadow: var(--app-shadow);
  overflow-x: auto;
  scrollbar-width: none;
}
.dev-tabbar::-webkit-scrollbar { display: none; }
.dev-tabbar .dev-tab {
  flex: 0 0 auto;
  height: auto;
  margin-left: 0 !important;
  padding: 7px 12px;
  border: 0;
  background: transparent;
  color: var(--el-text-color-regular);
  font-size: 14px;
  border-radius: 7px;
}
.dev-tabbar .dev-tab:hover { background: var(--el-fill-color-light); color: var(--el-text-color-primary); }
.dev-tabbar .dev-tab.on {
  background: var(--el-color-primary-light-9);
  color: var(--el-color-primary);
  font-weight: 600;
}
.dev-tab-more { margin-left: auto; }

/* ---- 合并卡片：每个 tab 顶部的操作条 ---- */
/* ---- 存储/文件/服务/能力 合并卡片 ---- */
.feat-panel { padding-top: 12px; }

/* ---- 设备摘要 + 主 tab + 概览 ---- */
.offline-tip { margin: 0 0 12px; }
.fp { font-size: 12px; cursor: help; }
/* 设备摘要与页签跟随页面滚动，不再吸顶固定（吸顶会一直占住视口） */
.dev-sticky { position: static; }
.dev-head { padding: 12px 18px; margin-bottom: 8px; }
.dh-top { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
.dh-top h2 { margin: 0; font-size: 18px; font-weight: 650; letter-spacing: 0.01em; }
.dh-top .back { padding-left: 0; }
.ver-tag { font-variant-numeric: tabular-nums; }
.dh-meta {
  display: flex; flex-wrap: wrap; align-items: center; gap: 4px 14px;
  margin-top: 8px; font-size: 12px; color: var(--el-text-color-secondary);
}
.dh-meta > span { white-space: nowrap; }
.dh-ts { margin-left: auto; }
.dev-tabs { margin-bottom: 12px; }
.nav-denied { margin-bottom: 12px; }
.dev-tabs :deep(.el-tabs__header) {
  margin: 0; padding: 5px 6px; background: var(--el-bg-color);
  border: 1px solid var(--el-border-color-lighter); border-radius: 10px;
  box-shadow: var(--app-shadow);
}
.dev-tabs :deep(.el-tabs__nav-wrap)::after { display: none; }
.dev-tabs :deep(.el-tabs__nav-scroll) { overflow-x: auto; scrollbar-width: none; }
.dev-tabs :deep(.el-tabs__nav-scroll)::-webkit-scrollbar { display: none; }
.dev-tabs :deep(.el-tabs__nav) { display: flex; gap: 2px; }
.dev-tabs :deep(.el-tabs__active-bar) { display: none; }
.dev-tabs :deep(.el-tabs__item) {
  height: auto; padding: 7px 15px !important; line-height: 1.4;
  font-size: 14px; border-radius: 7px; color: var(--el-text-color-regular);
  white-space: nowrap;
}
.dev-tabs :deep(.el-tabs__item:hover) { background: var(--el-fill-color-light); color: var(--el-text-color-primary); }
.dev-tabs :deep(.el-tabs__item.is-active) {
  background: var(--el-color-primary-light-9); color: var(--el-color-primary); font-weight: 600;
}
.dev-tabs :deep(.el-tabs__content) { display: none; }
/* 页签带图标与语义分组：11 项平铺时先靠图标找到「系统 / 外设」那一块 */
.dev-tab-lbl {
  display: inline-flex;
  align-items: center;
  gap: 6px;
}
.dev-tab-lbl .el-icon { font-size: 15px; opacity: 0.85; }
.dev-tab-lbl.sep {
  padding-left: 12px;
}
.dev-tab-lbl.sep::before {
  content: '';
  width: 1px;
  height: 15px;
  margin-right: 8px;
  background: var(--el-border-color);
  opacity: 0.8;
}
.dev-tabs :deep(.el-tabs__item.is-active) .dev-tab-lbl.sep::before { opacity: 0.35; }

.feat-tabs.hide-nav > :deep(.el-tabs__header) { display: none; }
.feat-tabs.hide-nav :deep(.el-tabs__content) { padding-top: 0; }

.monitor-switch { margin-bottom: 12px; }

.ov-wrap { display: flex; flex-direction: column; gap: 12px; }
.ov-kpis { row-gap: 12px; }
.ov-kpi { height: 100%; }
.ov-kpi :deep(.el-card__body) { padding: 12px 14px; }
.ov-card { min-width: 0; }
.ov-card :deep(.el-card__body) { padding: 14px 16px; }
.ov-k-head { display: flex; align-items: center; gap: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.ov-k-head .ov-sub { margin-left: auto; }
.ov-k-stat { margin-top: 6px; }
.ov-k-stat :deep(.el-statistic__number) {
  font-size: 30px; font-weight: 650; line-height: 1.1;
  letter-spacing: -0.02em; font-variant-numeric: tabular-nums;
}
.ov-k-stat.ov-k-sm :deep(.el-statistic__number) { font-size: 16px; font-weight: 600; padding: 11px 0 8px; letter-spacing: 0; }
.ov-k-unit { font-size: 14px; font-weight: 500; color: var(--el-text-color-secondary); margin-left: 2px; }
.ov-k-foot { margin-top: 2px; }
.ov-bar { margin-top: 10px; }
.ov-sub { font-size: 12px; color: var(--el-text-color-secondary); }
.ov-grid { display: grid; grid-template-columns: minmax(0, 1.7fr) minmax(0, 1fr); gap: 12px; }
.ov-notes {
  display: flex;
  flex-direction: column;
  gap: 8px;
}
.ov-note { cursor: pointer; }
.ov-note :deep(.el-alert__title) { font-size: 13px; font-weight: 600; }
.ov-note :deep(.el-alert__description) { margin: 2px 0 0; font-size: 12px; }
.ov-note-row { display: flex; align-items: center; gap: 8px; min-width: 0; }
.ov-note-d {
  min-width: 0;
  font-size: 12px;
  color: var(--el-text-color-secondary);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.ov-note-act { flex: none; font-size: 12px; color: var(--el-color-primary); }
.ov-acts { display: flex; flex-wrap: wrap; gap: 8px; }
.ov-acts .el-button { margin: 0; }
.ov-head { display: flex; align-items: center; gap: 10px; min-height: 24px; margin-bottom: 8px; }
.ov-title { font-size: 14px; font-weight: 650; }
.ov-legend {
  display: flex; align-items: center; gap: 6px; font-size: 12px;
  color: var(--el-text-color-secondary); font-variant-numeric: tabular-nums;
}
.ov-dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; margin-left: 6px; }
.ov-dir { margin-top: 2px; font-size: 11px; text-align: right; }
.ov-dot.cpu { background: var(--chart-cpu); }
.ov-dot.mem { background: var(--chart-mem); }
.ov-spark { height: 150px; }
.ov-spark svg { width: 100%; height: 150px; display: block; }
.ov-grid-line { stroke: var(--el-border-color-lighter); stroke-width: 1; vector-effect: non-scaling-stroke; stroke-dasharray: 3 4; }
.ov-line { fill: none; stroke-width: 2; vector-effect: non-scaling-stroke; stroke-linejoin: round; stroke-linecap: round; }
.ov-line.cpu { stroke: var(--chart-cpu); }
.ov-line.mem { stroke: var(--chart-mem); }
.ov-empty { padding: 14px 0; font-size: 12px; color: var(--el-text-color-placeholder); }
.ov-wait { padding: 62px 0; text-align: center; }
.ov-disk + .ov-disk { margin-top: 10px; }
.ov-disk-top { display: flex; align-items: baseline; gap: 10px; font-size: 12px; margin-bottom: 4px; }
.ov-disk-top .ov-sub { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.ov-pct { margin-left: auto; font-weight: 600; font-variant-numeric: tabular-nums; }
.ov-pct.warn { color: var(--el-color-warning); }
.ov-pct.bad { color: var(--el-color-danger); }
.ov-kv :deep(.el-descriptions__cell) { padding: 6px 10px; }
.ov-kv :deep(.el-descriptions__label) {
  width: 72px; color: var(--el-text-color-secondary); font-weight: 500; font-size: 12px;
  line-height: 18px; white-space: nowrap; vertical-align: top;
}
.ov-kv :deep(.el-descriptions__content) { font-size: 12px; line-height: 18px; word-break: break-word; }
.ov-val { font-weight: 500; word-break: break-word; line-height: 18px; }
.ov-val.temp-hot { color: var(--el-color-danger); }
.ov-val.disk-warn { color: var(--el-color-warning); }
.ov-val.disk-bad { color: var(--el-color-danger); }
/* 分组标题：把「硬件」「接入与身份」「证书」分开，字段不再平铺成一长条清单 */
.sys-sec { margin: 14px 0 6px; font-size: 12px; font-weight: 600; color: var(--el-text-color-secondary); }
.sys-sec.first { margin-top: 2px; }
.sys-blocks { display: grid; grid-template-columns: 1fr; gap: 0 16px; }
.sys-blocks.split { grid-template-columns: repeat(2, minmax(0, 1fr)); }
.sys-block { min-width: 0; }
.sys-foot { margin-top: 12px; padding-top: 8px; border-top: 1px solid var(--el-border-color-lighter); font-size: 11.5px; color: var(--el-text-color-secondary); }
@media (max-width: 1100px) {
  .ov-grid { grid-template-columns: 1fr; }
  .sys-blocks.split { grid-template-columns: 1fr; }
}
@media (max-width: 760px) {
  .dev-head { padding: 10px 12px; }
  /* 一行放不下时按钮会掉到第二行、孤零零挂在左边；
     手机上改成不换行，设备 ID 让位（截断 + title 看全名） */
  .dh-top { gap: 6px; flex-wrap: nowrap; }
  .dh-top h2 { font-size: 16px; min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .dh-top .spacer { flex: 1 1 4px; min-width: 0; }
  .dh-meta { gap: 2px 10px; margin-top: 6px; }
  .dev-tabs {
    padding: 4px;
    mask-image: linear-gradient(to right, #000 calc(100% - 22px), transparent);
  }
  .dev-tabs :deep(.el-tabs__item) { padding: 7px 11px !important; font-size: 13px; }
  .ov-kpis { row-gap: 8px; }
  .ov-card :deep(.el-card__body) { padding: 12px; }
  .ov-kpi :deep(.el-card__body) { padding: 10px 12px; }
  .ov-k-stat :deep(.el-statistic__number) { font-size: 24px; }
  .ov-k-stat.ov-k-sm :deep(.el-statistic__number) { font-size: 14px; padding: 8px 0 7px; }
  .ov-spark, .ov-spark svg { height: 120px; }
  /* 手机上不再隐藏图例：两条线没有图例就分不清谁是谁，改成换行放一行 */
  .ov-head { flex-wrap: wrap; row-gap: 2px; }
  .ov-legend { order: 6; flex-basis: 100%; }
  .dh-ts { display: none; }
}
.period { width: 84px; }
.back { margin-right: 2px; padding: 0 6px; }
.back .el-icon { margin-right: 2px; }
:deep(.el-table .cell) { white-space: nowrap; }
.series-label { flex: none; font-size: 12px; line-height: 30px; color: var(--el-text-color-secondary); }
.series-select { flex: 1; min-width: 0; }
.proc-pick-query { width: 240px; }
.proc-pick-added, .added { margin-left: 6px; font-size: 11px; color: var(--el-text-color-secondary); }
.series-pop-head { margin-bottom: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.series-pop-actions { display: flex; justify-content: flex-end; gap: 4px; }
.series-tip { margin: -4px 0 10px; font-size: 12px; color: var(--el-text-color-secondary); }

.caps-rows { min-width: 0; }
.caps-kv :deep(.el-descriptions__label) { width: 100px; color: var(--el-text-color-secondary); font-weight: 400; font-size: 12px; }
.caps-kv :deep(.el-descriptions__content) { font-size: 13px; word-break: break-all; }
.caps-cap {
  display: flex;
  flex-wrap: wrap;
  align-items: baseline;
  gap: 6px 22px;
  padding: 2px 6px;
  margin: -2px -6px;
  border-radius: 6px;
}
.caps-cap.clickable { cursor: pointer; }
.caps-cap.clickable:hover { background: var(--el-fill-color-light); }
.cap-item { display: inline-flex; align-items: baseline; gap: 6px; min-width: 0; }
.cap-k { flex: none; font-size: 12px; color: var(--el-text-color-secondary); white-space: nowrap; }
.cap-v { font-size: 13px; color: var(--el-text-color-primary); }
.cap-item.off .cap-v { color: var(--el-text-color-secondary); }
.cap-dot {
  display: inline-block;
  width: 6px; height: 6px;
  margin-right: 5px;
  border-radius: 50%;
  vertical-align: 1px;
  background: var(--el-text-color-placeholder);
}
.cap-dot.on { background: var(--el-color-success); }
.cap-tags { display: inline-flex; flex-wrap: wrap; gap: 4px; }
.caps-cfg-tag { margin-left: 6px; }
.caps-cfg-ver { margin-left: 8px; font-size: 12px; }
.args { font-size: 12px; color: var(--el-text-color-regular); white-space: pre-wrap; word-break: break-all; }
.caps-token { display: inline-flex; align-items: center; gap: 6px; flex-wrap: wrap; }
.caps-drawer :deep(.el-drawer__header) { margin: 0; padding: 14px 20px 12px; border-bottom: 1px solid var(--el-border-color-lighter); align-items: flex-start; }
.caps-drawer :deep(.el-drawer__body) { padding: 14px 20px; }
.caps-drawer :deep(.el-drawer__footer) { padding: 10px 20px 12px; border-top: 1px solid var(--el-border-color-lighter); }
.caps-dh { display: flex; flex-direction: column; gap: 4px; min-width: 0; }
.caps-dh-t { font-size: 16px; font-weight: 650; color: var(--el-text-color-primary); line-height: 1.3; }
.caps-dh-m { display: flex; align-items: center; flex-wrap: wrap; gap: 6px 10px; font-size: 12px; color: var(--el-text-color-secondary); }
.caps-dh-m code { padding: 1px 6px; border-radius: 4px; background: var(--el-fill-color-light); }
.caps-form { max-width: 100%; }
.caps-grid { display: flex; flex-direction: column; gap: 16px; align-items: stretch; }
.caps-sec { padding-top: 14px; border-top: 1px solid var(--el-border-color-lighter); }
.caps-sec:first-child { padding-top: 0; border-top: 0; }
.caps-sec-head { display: flex; align-items: baseline; flex-wrap: wrap; gap: 4px 10px; margin-bottom: 10px; }
.caps-sec-t { font-size: 13px; font-weight: 600; color: var(--el-text-color-primary); }
.caps-sec-d { font-size: 12px; color: var(--el-text-color-secondary); }
.caps-grid .el-form-item { margin-bottom: 12px; }
.caps-grid .el-form-item:last-child { margin-bottom: 0; }
.caps-grid :deep(.el-form-item__label) { font-size: 12px; color: var(--el-text-color-secondary); line-height: 24px; }
.caps-grid :deep(.el-form-item__content) { margin-left: 0 !important; min-width: 0; }
.caps-grid .vcontrol { display: flex; align-items: center; gap: 8px; min-width: 0; width: 100%; }
.caps-grid .vcontrol.stacked { flex-direction: column; align-items: flex-start; gap: 4px; }
.caps-grid .vcontrol.stacked .el-input,
.caps-grid .vcontrol.stacked .dict-chips { width: 100%; }
.vnote { margin: 0; font-size: 12px; line-height: 1.5; color: var(--el-text-color-secondary); }
.tty-allow { display: flex; flex-wrap: wrap; gap: 6px; align-items: center; }
.tty-allow .allow-input { width: 180px; }
.caps-actions { margin-top: 0; padding-top: 0; border-top: 0; }
.caps-dirty { display: inline-flex; align-items: center; gap: 6px; font-size: 12px; color: var(--el-color-warning); }
.caps-dirty::before { content: ''; width: 6px; height: 6px; border-radius: 50%; background: var(--el-color-warning); }
.caps-grid .vcontrol > .el-input { width: 100%; }

.sub { margin-left: 6px; font-size: 11px; color: var(--el-text-color-secondary); }
.num { font-variant-numeric: tabular-nums; }
.sync { font-size: 12px; }
.sync::before {
  content: '';
  display: inline-block;
  width: 6px;
  height: 6px;
  border-radius: 50%;
  margin-right: 6px;
  vertical-align: 1px;
  background: var(--el-text-color-placeholder);
}
.sync.ok::before { background: var(--el-color-success); }
.sync.warn::before { background: var(--el-color-warning); }
.sync.off::before { background: var(--el-text-color-placeholder); }
.metric-edit { padding: 6px 12px 12px 42px; }
.metric-form { max-width: 560px; }
.metric-card { padding: 2px 0; }
.metric-card-top { display: flex; align-items: center; gap: 6px; }
.metric-card-meta { margin-top: 3px; font-size: 12px; color: var(--el-text-color-secondary); }
/* Agent 可更新提示条与升级弹窗（el-alert 承载提示样式） */
.agent-upbar :deep(.el-alert__content) { flex: 1; min-width: 0; }
.agent-upbar :deep(.el-alert__title) { width: 100%; font-size: 13px; font-weight: 400; }
.agent-up-row { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
.agent-up-txt { font-size: 13px; min-width: 0; }
.agent-up-txt b { font-weight: 650; }
.agent-up-sub { margin-left: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.agent-up-hint { font-size: 12px; color: var(--el-text-color-secondary); }
.agent-up-tag { margin-left: 6px; }
.agent-up-btn { margin-left: 4px; }
.agent-ver-cell { display: inline-flex; align-items: center; flex-wrap: wrap; gap: 2px; }
.upg-head { display: flex; align-items: baseline; gap: 8px; margin-bottom: 10px; }
.upg-name { font-size: 15px; font-weight: 600; }
.upg-id { font-size: 12px; color: var(--el-text-color-secondary); }
.upg-desc { margin-bottom: 12px; }
.upg-from { font-family: var(--el-font-family-mono, monospace); }
.upg-arrow { margin: 0 6px; color: var(--el-text-color-secondary); }
@media (max-width: 899px) {
  .caps-drawer :deep(.el-drawer__body) { padding: 12px 14px; }
  .caps-drawer :deep(.el-drawer__header) { padding: 12px 14px 10px; }
  .caps-drawer :deep(.el-drawer__footer) { padding: 10px 14px; }
  .caps-actions { flex-wrap: wrap; }
}
@media (max-width: 599px) {
  .period { width: 76px; }
  .caps-cap { gap: 6px 14px; }
  .caps-kv :deep(.el-tag) { height: 20px; padding: 0 5px; font-size: 11px; }
}

</style>
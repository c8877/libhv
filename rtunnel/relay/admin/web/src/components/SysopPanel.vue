<template>
  <div class="sysop">
    <div class="sysop-head">
      <div class="sysop-title">
        系统运维
        <el-tag v-if="info" size="small" effect="plain" :type="info.root ? 'success' : 'warning'">
          {{ info.priv === 'root' ? 'root' : (info.priv === 'helper' ? 'root（辅助）' : '非 root') }}
        </el-tag>
        <span v-if="info" class="mono muted">{{ info.kernel }}</span>
      </div>
      <span class="spacer" />
      <el-button size="small" :loading="infoLoading" @click="loadInfo">刷新能力</el-button>
    </div>

    <el-alert v-if="info && !info.root" type="warning" :closable="false" show-icon
              title="没有 root 提权通路：strace 附加、防火墙规则、GPIO 与部分进程的 limits 可能读取失败，失败原因会显示在对应面板。" />
    <el-alert v-if="infoErr" type="error" :closable="false" show-icon :title="infoErr" />

    <el-tabs v-model="cat" class="sysop-cats" @tab-change="ensureCat">
      <!-- 设备：身份 / 时间与时钟 / 电源 / Agent 能力 -->
      <el-tab-pane label="设备" name="host" lazy>
        <DevicePanel
          :devid="devid"
          :agent-version="agentVersion"
          :caps="caps"
          :is-local="isLocal"
          @caps="emit('caps')"
          @refresh="emit('refresh')"
        />
      </el-tab-pane>

      <!-- 进程诊断 -->
      <el-tab-pane label="进程诊断" name="diag" lazy>
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">strace 附加</span>
            <span class="muted">跟踪指定进程一段时间的系统调用，结果只保留最后 N 行</span>
          </div>
          <el-form class="sysop-form strace-form" label-width="58px" @submit.prevent="runStrace">
            <el-form-item label="PID">
              <el-input v-model="straceForm.pid" placeholder="进程号" clearable>
                <template v-if="aiReady" #suffix>
                  <AiAssist mode="field" form-key="sysop.diag.strace" :devid="devid"
                            :values="straceAiValues" :context="straceAiContext" focus="pid"
                            @apply="applyStraceAssist" />
                </template>
              </el-input>
            </el-form-item>
            <el-form-item label="持续">
              <div class="strace-num">
                <el-input-number v-model="straceForm.seconds" :min="1" :max="20" controls-position="right" />
                <span class="unit">秒</span>
                <AiAssist v-if="aiReady" mode="field" form-key="sysop.diag.strace" :devid="devid"
                          :values="straceAiValues" :context="straceAiContext" focus="seconds"
                          @apply="applyStraceAssist" />
              </div>
            </el-form-item>
            <el-form-item label="行数">
              <div class="strace-num">
                <el-input-number v-model="straceForm.lines" :min="20" :max="800" :step="20" controls-position="right" />
                <AiAssist v-if="aiReady" mode="field" form-key="sysop.diag.strace" :devid="devid"
                          :values="straceAiValues" :context="straceAiContext" focus="lines"
                          @apply="applyStraceAssist" />
              </div>
            </el-form-item>
            <el-form-item label="syscall" class="strace-filter">
              <el-input v-model="straceForm.filter" placeholder="如 openat,read,write（留空=全部）" clearable>
                <template v-if="aiReady" #suffix>
                  <AiAssist mode="field" form-key="sysop.diag.strace" :devid="devid"
                            :values="straceAiValues" :context="straceAiContext" focus="filter"
                            @apply="applyStraceAssist" />
                </template>
              </el-input>
            </el-form-item>
            <el-form-item class="strace-acts" label=" ">
              <AiAssist v-if="aiReady" mode="form" form-key="sysop.diag.strace" :devid="devid"
                        :values="straceAiValues" :context="straceAiContext" @apply="applyStraceAssist" />
              <el-button type="primary" :loading="straceLoading" @click="runStrace">开始跟踪</el-button>
            </el-form-item>
          </el-form>
          <el-alert v-if="straceErr" type="error" :closable="false" show-icon :title="straceErr" />
          <template v-if="straceOut">
            <div class="sysop-meta">
              <el-tag size="small" effect="plain">{{ straceOut.comm || 'pid ' + straceOut.pid }}</el-tag>
              <el-tag v-if="straceOut.truncated" size="small" type="warning" effect="plain">已截断</el-tag>
              <el-tag v-if="straceOut.timed_out" size="small" effect="plain">到时停止</el-tag>
              <span class="muted">共 {{ straceOut.total_lines }} 行，显示 {{ (straceOut.lines || []).length }} 行</span>
              <span class="spacer" />
              <el-button link type="primary" size="small" @click="copy((straceOut.lines || []).join('\n'))">复制</el-button>
            </div>
            <pre class="sysop-pre">{{ (straceOut.lines || []).join('\n') }}</pre>
          </template>
        </div>

        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">崩溃转储</span>
            <span class="muted">core_pattern、dumpable 与已有 core 文件</span>
            <span class="spacer" />
            <el-button v-if="canControl && coreOut" size="small" @click="openCoreDlg">修改</el-button>
            <el-button size="small" :loading="coreLoading" @click="loadCore">读取</el-button>
          </div>
          <el-alert v-if="coreErr" type="error" :closable="false" show-icon :title="coreErr" />
          <template v-if="coreOut">
            <el-descriptions :column="isPhone ? 1 : 2" border size="small">
              <el-descriptions-item label="core_pattern">
                <span class="mono">{{ coreOut.pattern || '—' }}</span>
              </el-descriptions-item>
              <el-descriptions-item label="core_uses_pid">{{ coreOut.uses_pid || '—' }}</el-descriptions-item>
              <el-descriptions-item label="suid_dumpable">{{ coreOut.suid_dumpable || '—' }}</el-descriptions-item>
              <el-descriptions-item label="systemd-coredump">{{ coreOut.systemd ? '已启用' : '未启用' }}</el-descriptions-item>
            </el-descriptions>
            <el-table v-if="(coreOut.files || []).length" :data="coreOut.files" size="small" class="sysop-table">
              <el-table-column v-if="!isPhone" prop="dir" label="目录" min-width="180" show-overflow-tooltip />
              <el-table-column prop="name" label="文件" min-width="220" show-overflow-tooltip />
              <el-table-column label="大小" width="100">
                <template #default="{ row }">{{ bytes(row.size) }}</template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="时间" width="170">
                <template #default="{ row }">{{ time(row.mtime_ms) }}</template>
              </el-table-column>
            </el-table>
            <el-empty v-else description="没有找到 core 文件" :image-size="50" />
          </template>
        </div>
      </el-tab-pane>

      <!-- 系统诊断 -->
      <el-tab-pane label="系统诊断" name="sysdiag" lazy>
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">设备概览</span>
            <span class="muted">负载、内存、根分区与 SoC 温度</span>
            <span class="spacer" />
            <el-button size="small" :loading="sysinfoLoading" @click="loadSysinfo">刷新</el-button>
          </div>
          <el-alert v-if="sysinfoErr" type="error" :closable="false" show-icon :title="sysinfoErr" />
          <el-descriptions v-if="sysinfo" :column="isPhone ? 1 : 2" border size="small">
            <el-descriptions-item label="主机名">{{ sysinfo.hostname || '—' }}</el-descriptions-item>
            <el-descriptions-item label="系统">{{ sysinfo.os || '—' }}</el-descriptions-item>
            <el-descriptions-item label="内核">
              <span class="mono">{{ sysinfo.kernel }}</span>
              <span class="muted"> {{ sysinfo.arch }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="运行时长">{{ sysinfo.uptime }}</el-descriptions-item>
            <el-descriptions-item label="负载">
              <span class="mono">{{ (sysinfo.load || []).join('  ') }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="CPU">
              {{ sysinfo.cpu_count }} 核<span class="muted"> {{ sysinfo.cpu_model || '' }}</span>
            </el-descriptions-item>
            <el-descriptions-item label="内存">
              <template v-if="sysinfo.mem && sysinfo.mem.total_kb">
                {{ bytes(memUsed()) }} / {{ bytes(sysinfo.mem.total_kb * 1024) }}
                <span class="muted">（可用 {{ bytes((sysinfo.mem.avail_kb || 0) * 1024) }}）</span>
              </template>
              <span v-else class="muted">—</span>
            </el-descriptions-item>
            <el-descriptions-item label="根分区">
              <template v-if="sysinfo.root_fs">
                {{ bytes(sysinfo.root_fs.used) }} / {{ bytes(sysinfo.root_fs.total) }}
                <span class="muted">（可用 {{ bytes(sysinfo.root_fs.avail) }}）</span>
              </template>
              <span v-else class="muted">—</span>
            </el-descriptions-item>
            <el-descriptions-item label="温度">
              <span v-if="sysinfo.thermal">{{ sysinfo.thermal.temp_c }} ℃
                <span class="muted">{{ sysinfo.thermal.zone }}</span></span>
              <span v-else class="muted">—</span>
            </el-descriptions-item>
          </el-descriptions>
        </div>

        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">诊断命令</span>
            <span class="muted">固定白名单命令，输出在设备侧截断</span>
          </div>
          <el-form class="sysop-form" inline @submit.prevent="runDiag">
            <el-form-item label="项目">
              <el-select v-model="diagForm.cmd" class="w-diag" filterable @change="onDiagCmd">
                <el-option-group v-for="g in diagGroups" :key="g.label" :label="g.label">
                  <el-option v-for="c in g.items" :key="c.id" :label="c.label" :value="c.id" />
                </el-option-group>
              </el-select>
            </el-form-item>
            <el-form-item v-if="diagNeedsHost" label="目标">
              <el-input v-model="diagForm.host" class="w-host" placeholder="IP / 域名" clearable>
                <template v-if="aiReady" #suffix>
                  <AiAssist mode="field" form-key="sysop.diag.diag_cmd" :devid="devid"
                            :values="diagAiValues" :context="diagAiContext" focus="host"
                            @apply="applyDiagAssist" />
                </template>
              </el-input>
            </el-form-item>
            <el-form-item v-if="diagNeedsIface" label="接口">
              <el-input v-model="diagForm.ifname" class="w-iface" placeholder="eth0" clearable />
            </el-form-item>
            <template v-if="diagNeedsLines">
              <el-form-item label="行数">
                <div class="ai-fld">
                  <el-input-number v-model="diagForm.lines" :min="10" :max="2000" :step="50" controls-position="right" />
                  <AiAssist v-if="aiReady" mode="field" form-key="sysop.diag.diag_cmd" :devid="devid"
                            :values="diagAiValues" :context="diagAiContext" focus="lines"
                            @apply="applyDiagAssist" />
                </div>
              </el-form-item>
              <el-form-item label="过滤">
                <el-input v-model="diagForm.pattern" class="w-filter" placeholder="关键字（可选）" clearable>
                  <template v-if="aiReady" #suffix>
                    <AiAssist mode="field" form-key="sysop.diag.diag_cmd" :devid="devid"
                              :values="diagAiValues" :context="diagAiContext" focus="pattern"
                              @apply="applyDiagAssist" />
                  </template>
                </el-input>
              </el-form-item>
            </template>
            <el-form-item>
              <AiAssist v-if="aiReady" mode="form" form-key="sysop.diag.diag_cmd" :devid="devid"
                        :values="diagAiValues" :context="diagAiContext" @apply="applyDiagAssist" />
              <el-button type="primary" :loading="diagLoading" @click="runDiag">执行</el-button>
            </el-form-item>
          </el-form>
          <el-alert v-if="diagErr" type="error" :closable="false" show-icon :title="diagErr" />
          <template v-if="diagOut">
            <div class="sysop-meta">
              <el-tag size="small" effect="plain">{{ diagOut.title || diagOut.cmd }}</el-tag>
              <el-tag v-if="diagOut.exit_code" size="small" type="warning" effect="plain">
                exit {{ diagOut.exit_code }}
              </el-tag>
              <el-tag v-if="diagOut.truncated" size="small" type="warning" effect="plain">已截断</el-tag>
              <span class="spacer" />
              <el-button link type="primary" size="small" @click="copy(diagOut.text)">复制</el-button>
            </div>
            <el-table v-if="(diagOut.rows || []).length" :data="diagOut.rows" size="small" class="sysop-table">
              <el-table-column prop="zone" label="zone" width="130" />
              <el-table-column prop="type" label="类型" min-width="120" />
              <el-table-column label="温度" width="100">
                <template #default="{ row }">{{ row.temp_c }} ℃</template>
              </el-table-column>
              <el-table-column prop="trip_c" label="阈值" width="100" />
            </el-table>
            <pre v-if="diagOut.text" class="sysop-pre">{{ diagOut.text }}</pre>
          </template>
        </div>
      </el-tab-pane>

      <!-- 资源限制 -->
      <el-tab-pane label="资源限制" name="limits" lazy>
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">rlimit</span>
            <span class="muted">读取 /proc/&lt;pid&gt;/limits，留空则读 agent 自身</span>
          </div>
          <el-form class="sysop-form" inline @submit.prevent="loadLimits">
            <el-form-item label="PID">
              <el-input v-model="limitsForm.pid" class="w-pid" placeholder="留空=agent 进程" clearable />
            </el-form-item>
            <el-form-item>
              <el-button type="primary" :loading="limitsLoading" @click="loadLimits">读取</el-button>
            </el-form-item>
          </el-form>
          <el-alert v-if="limitsErr" type="error" :closable="false" show-icon :title="limitsErr" />
          <template v-if="limitsOut">
            <div class="sysop-meta">
              <el-tag size="small" effect="plain">pid {{ limitsOut.pid }}</el-tag>
              <span class="mono">{{ limitsOut.comm }}</span>
            </div>
            <el-table :data="limitsOut.rows || []" size="small" class="sysop-table limits-table">
              <el-table-column prop="item" label="项目" min-width="180" />
              <el-table-column prop="soft" label="软限制" min-width="130" />
              <el-table-column prop="hard" label="硬限制" min-width="130" />
              <el-table-column prop="unit" label="单位" width="90" />
              <el-table-column v-if="canControl" label="操作" width="80">
                <template #default="{ row }">
                  <el-button link type="primary" size="small" :disabled="!row.key"
                             @click="openRlimitDlg(row)">调整</el-button>
                </template>
              </el-table-column>
            </el-table>
          </template>
        </div>
      </el-tab-pane>

      <!-- 防火墙 -->
      <el-tab-pane label="防火墙" name="fw" lazy>
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">防火墙规则</span>
            <span class="muted">自动探测 nft / iptables / ufw / firewalld，按优先级取第一个可用后端</span>
            <span class="spacer" />
            <el-button v-if="canMeta && fwOut && fwOut.backend" size="small" @click="openMeta('fw', fwOut.backend, fwOut.backend)">名称/备注</el-button>
            <el-button size="small" :loading="fwLoading" @click="loadFw">读取</el-button>
          </div>
          <el-alert v-if="fwErr" type="error" :closable="false" show-icon :title="fwErr" />
          <template v-if="fwOut">
            <div class="sysop-meta">
              <el-tag size="small" effect="plain" type="success">{{ fwOut.backend }}</el-tag>
              <span class="muted">{{ fwOut.root ? 'root 读取' : '非 root，只能读到部分规则' }}</span>
            </div>
            <el-alert v-if="!fwOut.editable" type="info" :closable="false" show-icon
                      title="当前后端只做只读展示；结构化增删仅支持 nftables 与 iptables。" />

            <template v-else>
              <el-form v-if="canControl" class="sysop-form" inline @submit.prevent="addFwRule">
                <el-form-item label="链">
                  <el-select v-model="fwForm.chain" class="w-chain" filterable placeholder="选择链">
                    <el-option v-for="c in fwOut.chains || []" :key="c.id"
                               :label="c.chain + ' · ' + c.table" :value="c.id">
                      <span class="mono">{{ c.chain }}</span>
                      <span class="muted"> · {{ c.table }} {{ c.hint }}</span>
                    </el-option>
                  </el-select>
                </el-form-item>
                <el-form-item label="规则">
                  <el-input v-model="fwForm.spec" class="w-spec" :placeholder="fwSpecExample" clearable>
                    <template v-if="aiReady" #suffix>
                      <AiAssist mode="field" form-key="sysop.fw.fw_add" :devid="devid"
                                :values="fwAiValues" :context="fwAiContext" focus="spec"
                                @apply="applyFwAssist" />
                    </template>
                  </el-input>
                </el-form-item>
                <el-form-item>
                  <AiAssist v-if="aiReady" mode="form" form-key="sysop.fw.fw_add" :devid="devid"
                            :values="fwAiValues" :context="fwAiContext" @apply="applyFwAssist" />
                  <el-button type="primary" :loading="fwForm.saving" @click="addFwRule">添加</el-button>
                </el-form-item>
              </el-form>
              <div class="muted fw-hint">{{ fwSpecHint }}</div>

              <el-table v-if="(fwOut.rules || []).length" :data="fwOut.rules" size="small"
                        class="sysop-table fw-table" max-height="380">
                <el-table-column label="链" :width="isPhone ? 100 : 140" show-overflow-tooltip>
                  <template #default="{ row }"><span class="mono">{{ row.chain }}</span></template>
                </el-table-column>
                <el-table-column label="规则" min-width="240">
                  <template #default="{ row }"><span class="mono fw-spec">{{ row.spec }}</span></template>
                </el-table-column>
                <el-table-column v-if="canControl" label="操作" width="76" fixed="right">
                  <template #default="{ row }">
                    <el-button link type="danger" size="small" @click="delFwRule(row)">删除</el-button>
                  </template>
                </el-table-column>
              </el-table>
              <el-empty v-else description="链里还没有规则" :image-size="50" />
            </template>

            <el-collapse v-if="(fwOut.sections || []).length" class="fw-raw">
              <el-collapse-item title="原始规则输出" name="raw">
                <div v-for="(s, i) in fwOut.sections || []" :key="i" class="sysop-sec">
                  <div class="sysop-sec-h">
                    <span class="mono">{{ s.title }}</span>
                    <span class="spacer" />
                    <el-button link type="primary" size="small" @click="copy(s.text)">复制</el-button>
                  </div>
                  <pre class="sysop-pre">{{ s.text }}</pre>
                </div>
              </el-collapse-item>
            </el-collapse>
          </template>
        </div>
      </el-tab-pane>

      <!-- 网络 -->
      <el-tab-pane label="网络" name="net" lazy>
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">地址配置</span>
            <span class="muted" v-if="netCfg">
              {{ netCfg.backend_name }}<template v-if="netCfg.config_dir"> · {{ netCfg.config_dir }}</template>
            </span>
            <span class="spacer" />
            <el-button size="small" :loading="netCfgLoading" @click="loadNetCfg">读取</el-button>
          </div>
          <el-alert v-if="applyPending.active" type="warning" :closable="false" show-icon class="apply-alert">
            <template #title>
              <span>{{ applyPending.ifname }} 的配置已应用，{{ applyPending.left }} 秒后自动回滚</span>
              <el-button size="small" type="primary" class="apply-btn" @click="confirmNet">保留此配置</el-button>
              <el-button size="small" @click="rollbackNet">立即回滚</el-button>
            </template>
          </el-alert>
          <el-alert v-if="netCfg && !netCfg.persistent" type="info" :closable="false" show-icon
                    :title="netCfg.note || '这台设备的网络不由界面管理，只能做临时配置。'" />
          <el-alert v-if="netCfgErr" type="error" :closable="false" show-icon :title="netCfgErr" />
          <el-table v-if="netCfg" :data="netCfg.interfaces || []" size="small" class="sysop-table">
            <el-table-column prop="ifname" label="接口" min-width="90" />
            <el-table-column v-if="!isPhone" prop="state" label="状态" width="86" />
            <el-table-column label="地址" min-width="150">
              <template #default="{ row }">
                <span v-if="(row.addresses || []).length" class="mono">{{ row.addresses.join(', ') }}</span>
                <span v-else class="muted">—</span>
              </template>
            </el-table-column>
            <el-table-column label="方式" width="86">
              <template #default="{ row }">
                <el-tag size="small" effect="plain"
                        :type="row.method === 'static' ? 'success' : (row.method === 'dhcp' ? 'info' : 'warning')">
                  {{ row.method === 'static' ? '静态'
                     : (row.method === 'dhcp' ? 'DHCP' : (row.method === 'none' ? '未配置' : '未知')) }}
                </el-tag>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" prop="gateway" label="网关" min-width="110" />
            <el-table-column v-if="!isPhone" label="DNS" min-width="120">
              <template #default="{ row }">{{ (row.dns || []).join(', ') || '—' }}</template>
            </el-table-column>
            <el-table-column v-if="canControl" label="操作" width="76" fixed="right">
              <template #default="{ row }">
                <el-button link type="primary" size="small"
                           :disabled="row.ifname === 'lo' || !netCfg.persistent"
                           @click="openNetDlg(row)">配置</el-button>
              </template>
            </el-table-column>
          </el-table>
        </div>

        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">ip</span>
            <span class="muted">地址、链路、路由与邻居表</span>
          </div>
          <div class="sysop-form">
            <el-radio-group v-model="ipScope" size="small" @change="loadIp">
              <el-radio-button value="addr">地址</el-radio-button>
              <el-radio-button value="link">链路</el-radio-button>
              <el-radio-button value="route">路由</el-radio-button>
              <el-radio-button value="neigh">邻居</el-radio-button>
            </el-radio-group>
            <el-button size="small" :loading="ipLoading" @click="loadIp">刷新</el-button>
            <template v-if="canControl">
              <el-button size="small" @click="openAddrDlg">添加地址</el-button>
              <el-button v-if="ipScope === 'route'" size="small" @click="openRouteDlg">添加路由</el-button>
              <el-button size="small" @click="openRenameDlg">接口改名</el-button>
            </template>
          </div>
          <el-alert v-if="ipErr" type="error" :closable="false" show-icon :title="ipErr" />
          <template v-if="ipOut">
            <el-table :data="ipOut.rows || []" size="small" class="sysop-table">
              <template v-if="ipScope === 'addr'">
                <el-table-column prop="ifname" label="接口" min-width="90" />
                <el-table-column label="名称 / 备注" min-width="130">
                  <template #default="{ row }">
                    <div class="sysop-alias">
                      <span>{{ labelOf('ip', row.ifname) }}</span>
                      <el-button v-if="canMeta" class="sysop-edit" link size="small" aria-label="编辑名称与备注"
                                 @click="openMeta('ip', row.ifname, row.ifname)">
                        <el-icon><EditPen /></el-icon>
                      </el-button>
                    </div>
                    <div v-if="noteOf('ip', row.ifname)" class="sysop-note">{{ noteOf('ip', row.ifname) }}</div>
                  </template>
                </el-table-column>
                <el-table-column prop="family" label="族" width="60" />
                <el-table-column prop="address" label="地址" min-width="120" />
                <el-table-column prop="prefixlen" label="前缀" width="60" />
                <el-table-column v-if="!isPhone" prop="scope" label="作用域" width="90" />
                <el-table-column v-if="canControl" label="操作" width="72" fixed="right">
                  <template #default="{ row }">
                    <el-button link type="danger" size="small" :disabled="row.ifname === 'lo'"
                               @click="delAddr(row)">删除</el-button>
                  </template>
                </el-table-column>
              </template>
              <template v-else-if="ipScope === 'link'">
                <el-table-column prop="ifname" label="接口" min-width="100" />
                <el-table-column label="名称 / 备注" min-width="130">
                  <template #default="{ row }">
                    <div class="sysop-alias">
                      <span>{{ labelOf('ip', row.ifname) }}</span>
                      <el-button v-if="canMeta" class="sysop-edit" link size="small" aria-label="编辑名称与备注"
                                 @click="openMeta('ip', row.ifname, row.ifname)">
                        <el-icon><EditPen /></el-icon>
                      </el-button>
                    </div>
                    <div v-if="noteOf('ip', row.ifname)" class="sysop-note">{{ noteOf('ip', row.ifname) }}</div>
                  </template>
                </el-table-column>
                <el-table-column prop="state" label="状态" width="90" />
                <el-table-column v-if="!isPhone" prop="mtu" label="MTU" width="80" />
                <el-table-column prop="mac" label="MAC" min-width="150" />
                <el-table-column v-if="canControl" label="操作" width="96" fixed="right">
                  <template #default="{ row }">
                    <span v-if="row.ifname === 'lo'" class="muted">—</span>
                    <el-dropdown v-else trigger="click" @command="(cmd) => onLinkCmd(row, cmd)">
                      <el-button link type="primary" size="small">控制<el-icon class="el-icon--right"><ArrowDown /></el-icon></el-button>
                      <template #dropdown>
                        <el-dropdown-menu>
                          <el-dropdown-item command="up" :disabled="row.state === 'up' || row.ifname === 'lo'">启用</el-dropdown-item>
                          <el-dropdown-item command="down" :disabled="row.state === 'down' || row.ifname === 'lo'">停用</el-dropdown-item>
                          <el-dropdown-item command="rename" :disabled="row.ifname === 'lo'" divided>改名</el-dropdown-item>
                        </el-dropdown-menu>
                      </template>
                    </el-dropdown>
                  </template>
                </el-table-column>
              </template>
              <template v-else-if="ipScope === 'route'">
                <el-table-column prop="dst" label="目标" min-width="120" />
                <el-table-column prop="gateway" label="网关" min-width="110" />
                <el-table-column prop="dev" label="接口" min-width="80" />
                <el-table-column v-if="!isPhone" prop="protocol" label="协议" width="90" />
                <el-table-column v-if="!isPhone" prop="metric" label="metric" width="90" />
                <el-table-column v-if="canControl" label="操作" width="76" fixed="right">
                  <template #default="{ row }">
                    <el-button link type="danger" size="small" :disabled="row.protocol === 'kernel'"
                               @click="delRoute(row)">删除</el-button>
                  </template>
                </el-table-column>
              </template>
              <template v-else>
                <el-table-column prop="ip" label="地址" min-width="130" />
                <el-table-column prop="dev" label="接口" min-width="90" />
                <el-table-column v-if="!isPhone" prop="lladdr" label="MAC" min-width="150" />
                <el-table-column prop="state" label="状态" width="90" />
              </template>
            </el-table>
            <template v-if="!ipOut.parsed && ipOut.text">
              <div class="sysop-sec-h"><span class="mono">原始输出</span></div>
              <pre class="sysop-pre">{{ ipOut.text }}</pre>
            </template>
            <el-empty v-else-if="!(ipOut.rows || []).length" description="没有条目" :image-size="50" />
          </template>
        </div>

        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">ping</span>
            <span class="muted">从设备侧发起，支持 IP 或主机名</span>
          </div>
          <el-form class="sysop-form" inline @submit.prevent="runPing">
            <el-form-item label="目标">
              <el-input v-model="pingForm.host" class="w-host" placeholder="IP / 主机名" clearable />
            </el-form-item>
            <el-form-item label="次数">
              <el-input-number v-model="pingForm.count" :min="1" :max="10" controls-position="right" />
            </el-form-item>
            <el-form-item>
              <el-button type="primary" :loading="pingLoading" @click="runPing">测试</el-button>
            </el-form-item>
          </el-form>
          <el-alert v-if="pingErr" type="error" :closable="false" show-icon :title="pingErr" />
          <template v-if="pingOut">
            <div class="sysop-meta">
              <el-tag size="small" :type="pingOut.reachable ? 'success' : 'danger'" effect="plain">
                {{ pingOut.reachable ? '可达' : '不可达' }}
              </el-tag>
              <span class="mono">{{ pingOut.summary || 'exit ' + pingOut.exit_code }}</span>
            </div>
            <pre class="sysop-pre">{{ pingOut.text }}</pre>
          </template>
        </div>
      </el-tab-pane>

      <!-- 用户 -->
      <el-tab-pane label="用户" name="users" lazy>
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">账号与会话</span>
            <span class="muted">/etc/passwd 与在线登录</span>
            <span class="spacer" />
            <el-button size="small" :loading="usersLoading" @click="loadUsers">读取</el-button>
          </div>
          <el-alert v-if="usersErr" type="error" :closable="false" show-icon :title="usersErr" />
          <template v-if="usersOut">
            <el-table :data="usersOut.users || []" size="small" class="sysop-table users-table" max-height="420">
              <el-table-column prop="name" label="用户" min-width="110" />
              <el-table-column v-if="!isPhone" label="名称 / 备注" min-width="140">
                <template #default="{ row }">
                  <div class="sysop-alias">
                    <span>{{ labelOf('users', row.name) }}</span>
                    <el-button v-if="canMeta" class="sysop-edit" link size="small" aria-label="编辑名称与备注"
                               @click="openMeta('users', row.name, row.name)">
                      <el-icon><EditPen /></el-icon>
                    </el-button>
                  </div>
                  <div v-if="noteOf('users', row.name)" class="sysop-note">{{ noteOf('users', row.name) }}</div>
                </template>
              </el-table-column>
              <el-table-column prop="uid" label="UID" width="64" />
              <el-table-column v-if="!isPhone" prop="gid" label="GID" width="64" />
              <el-table-column v-if="!isPhone" prop="home" label="家目录" min-width="150" show-overflow-tooltip />
              <el-table-column v-if="!isPhone" prop="shell" label="Shell" min-width="150" show-overflow-tooltip />
              <el-table-column label="类型" width="72">
                <template #default="{ row }">
                  <el-tag size="small" effect="plain" :type="row.system ? 'info' : 'success'">
                    {{ row.system ? '系统' : '登录' }}
                  </el-tag>
                </template>
              </el-table-column>
              <el-table-column label="状态" width="76">
                <template #default="{ row }">
                  <el-tag v-if="row.locked === true" size="small" type="info">已锁定</el-tag>
                  <el-tag v-else-if="row.has_password === false" size="small" type="warning">无密码</el-tag>
                  <el-tag v-else-if="row.locked === false" size="small" type="success">正常</el-tag>
                  <span v-else class="muted">—</span>
                </template>
              </el-table-column>
              <el-table-column v-if="canControl" label="操作" width="80">
                <template #default="{ row }">
                  <span v-if="row.uid === 0 || row.locked === null ||
                             (row.locked && !row.has_password)" class="muted">—</span>
                  <el-button v-else link size="small" :type="row.locked ? 'primary' : 'danger'"
                             @click="toggleUserLock(row)">{{ row.locked ? '解锁' : '锁定' }}</el-button>
                </template>
              </el-table-column>
            </el-table>
            <div v-if="usersOut.sessions_text" class="sysop-sec">
              <div class="sysop-sec-h"><span class="mono">在线会话（w -h）</span></div>
              <pre class="sysop-pre">{{ usersOut.sessions_text }}</pre>
            </div>
          </template>
        </div>
      </el-tab-pane>

      <!-- 硬件 -->
            <el-tab-pane label="外设" name="dev" lazy>
        <div class="sysop-card peri-overview">
          <div class="sysop-card-h">
            <span class="sysop-card-t">硬件概览</span>
            <span class="muted">{{ periSummary }}</span>
            <span class="spacer" />
            <el-button size="small" :loading="periLoading" @click="loadPeripherals">刷新</el-button>
          </div>
          <div class="peri-chips">
            <el-check-tag v-for="p in periChips" :key="p.key" :checked="peri === p.key"
                          class="peri-chip" @change="peri = p.key">
              <span class="peri-dot" :class="p.on ? 'on' : 'off'" />
              <span class="peri-name">{{ p.label }}</span>
              <span class="peri-state">{{ p.text }}</span>
            </el-check-tag>
          </div>
          <div class="peri-note muted small">
            没接硬件也能进来：状态会标成「未检测到」，配置项接上硬件后直接生效，不用重新登录。
          </div>
        </div>

        <el-tabs v-model="peri" class="peri-tabs">
          <el-tab-pane label="串口" name="serial">
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">串口</span>
            <span class="muted">agent 允许打开与已配置的串口；需要交互时进串口调试台</span>
            <span class="spacer" />
            <span class="muted small">{{ serialRows.length }} 个</span>
          </div>
          <AsyncState compact :empty="!serialRows.length" empty-text="没有可用串口"
                      empty-hint="agent 未配置 allow_tty 时，外设页只能看到已配置的串口">
          <el-table :data="serialRows" size="small" class="sysop-table">
            <el-table-column label="设备" min-width="150">
              <template #default="{ row }"><span class="mono">{{ row.path }}</span></template>
            </el-table-column>
            <el-table-column label="名称" min-width="120">
              <template #default="{ row }">
                <span :class="{ muted: !row.alias }">{{ row.alias || '未命名' }}</span>
              </template>
            </el-table-column>
            <el-table-column label="参数" :width="isPhone ? 92 : 120">
              <template #default="{ row }">
                <span class="mono">{{ row.baud }},{{ row.data_bits }}{{ row.parity }}{{ row.stop_bits }}</span>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="状态" width="96">
              <template #default="{ row }">
                <el-tag size="small" effect="plain" :type="serialTone(row.state)">
                  {{ serialStateText(row.state) }}
                </el-tag>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="收发" width="128">
              <template #default="{ row }">
                <span class="muted small">↓ {{ bytes(row.rx) }} · ↑ {{ bytes(row.tx) }}</span>
              </template>
            </el-table-column>
            <el-table-column v-if="!isLocal" label="操作" width="96" align="right">
              <template #default="{ row }">
                <el-button link type="primary" size="small"
                           @click="openSerial(row)">调试</el-button>
              </template>
            </el-table-column>
          </el-table>
          </AsyncState>
        </div>
          </el-tab-pane>

          <el-tab-pane label="GPIO" name="gpio">
        <div class="sysop-card gpio-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">GPIO</span>
            <span class="muted">双击芯片展开，逐脚配置方向与电平</span>
            <span class="spacer" />
            <el-button size="small" :loading="gpioLoading" @click="loadGpio">刷新</el-button>
          </div>
          <el-alert v-if="gpioErr" type="warning" :closable="false" show-icon :title="gpioErr" />
          <el-table v-if="(gpioOut && gpioOut.chips || []).length" ref="chipTableRef" :data="gpioOut.chips"
                    row-key="name" size="small" class="sysop-table gpio-chips"
                    @row-dblclick="onChipDblClick" @expand-change="onChipExpand">
            <el-table-column type="expand">
              <template #default="{ row }">
                <div class="gpio-lines" v-loading="chipLines(row.name).loading">
                  <el-alert v-if="chipLines(row.name).err" type="warning" :closable="false" show-icon
                            :title="chipLines(row.name).err" />
                  <el-table v-if="chipLines(row.name).rows.length" :data="chipLines(row.name).rows"
                            size="small" class="gpio-line-table">
                    <el-table-column label="引脚" :width="isPhone ? 56 : 92">
                      <template #default="{ row: l }">
                        <span class="mono">{{ l.num }}</span>
                      </template>
                    </el-table-column>
                    <el-table-column v-if="!isPhone" label="名称 / 备注" min-width="150">
                      <template #default="{ row: l }">
                        <div class="sysop-alias">
                          <span>{{ lineLabel(l) }}</span>
                          <el-button v-if="canMeta" class="sysop-edit" link size="small" aria-label="编辑名称与备注"
                                     @click="openMeta('gpio', String(l.num), l.name || ('gpio' + l.num))">
                            <el-icon><EditPen /></el-icon>
                          </el-button>
                        </div>
                        <div v-if="noteOf('gpio', String(l.num))" class="sysop-note">{{ noteOf('gpio', String(l.num)) }}</div>
                      </template>
                    </el-table-column>
                    <el-table-column v-if="!isPhone" label="用途" min-width="120" show-overflow-tooltip>
                      <template #default="{ row: l }">
                        <el-tag v-if="l.ours" size="small" type="success">本机</el-tag>
                        <span v-else-if="l.consumer" class="mono">{{ l.consumer }}</span>
                        <span v-else-if="l.busy" class="muted">被其他功能占用</span>
                        <span v-else class="muted">未占用</span>
                      </template>
                    </el-table-column>
                    <el-table-column label="方向" :width="isPhone ? 88 : 112">
                      <template #default="{ row: l }">
                        <el-select v-model="lineDraft(l).direction" size="small"
                                   :disabled="!canControl || busyOther(l)">
                          <el-option label="输入" value="in" />
                          <el-option label="输出" value="out" />
                        </el-select>
                      </template>
                    </el-table-column>
                    <el-table-column label="电平" :width="isPhone ? 64 : 86">
                      <template #default="{ row: l }">
                        <el-switch v-model="lineDraft(l).valueBool" size="small" inline-prompt
                                   active-text="开" inactive-text="关"
                                   :disabled="!canControl || busyOther(l) || lineDraft(l).direction !== 'out'" />
                      </template>
                    </el-table-column>
                    <el-table-column v-if="!isPhone" label="状态" width="80">
                      <template #default="{ row: l }">
                        <el-tag v-if="l.value !== null && l.value !== undefined" size="small"
                                :type="l.value ? 'success' : 'info'">{{ l.value ? '高' : '低' }}</el-tag>
                        <span v-else class="muted">—</span>
                      </template>
                    </el-table-column>
                    <el-table-column v-if="!isPhone" label="低有效" width="84">
                      <template #default="{ row: l }">
                        <el-switch v-model="lineDraft(l).activeLow" size="small" inline-prompt
                                   active-text="是" inactive-text="否"
                                   :disabled="!canControl || busyOther(l)" />
                      </template>
                    </el-table-column>
                    <el-table-column v-if="canControl" label="操作" :width="isPhone ? 112 : 150"
                                     :fixed="isPhone ? false : 'right'">
                      <template #default="{ row: l }">
                        <span v-if="busyOther(l)" class="muted">被占用</span>
                        <template v-else>
                          <el-button link type="primary" size="small" :loading="savingNum === l.num"
                                     @click="applyLine(l, row.name)">{{ l.ours ? '应用' : '申请' }}</el-button>
                          <el-dropdown trigger="click" @command="(cmd) => onLineCmd(l, row.name, cmd)">
                            <el-button link size="small" aria-label="更多操作">
                              <el-icon><MoreFilled /></el-icon>
                            </el-button>
                            <template #dropdown>
                              <el-dropdown-menu>
                                <el-dropdown-item command="read">读取状态</el-dropdown-item>
                                <el-dropdown-item v-if="l.ours" command="release" divided>释放引脚</el-dropdown-item>
                              </el-dropdown-menu>
                            </template>
                          </el-dropdown>
                        </template>
                      </template>
                    </el-table-column>
                  </el-table>
                  <el-empty v-else-if="!chipLines(row.name).loading" description="没有引脚" :image-size="44" />
                </div>
              </template>
            </el-table-column>
            <el-table-column label="芯片" :min-width="isPhone ? 96 : 120">
              <template #default="{ row }"><span class="mono">{{ row.name }}</span></template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="名称 / 备注" min-width="140">
              <template #default="{ row }">
                <div class="sysop-alias">
                  <span :class="{ muted: !chipAlias(row.name) }">{{ chipAlias(row.name) || '未命名' }}</span>
                  <el-button v-if="canMeta" class="sysop-edit" link size="small" aria-label="编辑芯片名称与备注"
                             @click="openMeta('gpio', row.name, row.name)">
                    <el-icon><EditPen /></el-icon>
                  </el-button>
                </div>
                <div v-if="noteOf('gpio', row.name)" class="sysop-note">{{ noteOf('gpio', row.name) }}</div>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" prop="label" label="标签" min-width="110" />
            <el-table-column label="引脚范围" :min-width="isPhone ? 90 : 110">
              <template #default="{ row }">
                <span class="mono">{{ row.base }}–{{ row.base + row.ngpio - 1 }}</span>
              </template>
            </el-table-column>
            <el-table-column label="已申请" :width="isPhone ? 72 : 86">
              <template #default="{ row }">
                <el-tag v-if="row.held" size="small" type="success">{{ row.held }}</el-tag>
                <span v-else class="muted">0</span>
              </template>
            </el-table-column>
          </el-table>
          <div v-else-if="gpioLoading" class="sysop-hint">正在读取 GPIO 芯片…</div>
          <div v-else-if="!gpioErr" class="sysop-hint">没有可用的 gpiochip；确认内核导出 gpiochip。</div>
        </div>
          </el-tab-pane>

          <el-tab-pane label="USB" name="usb">
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">USB</span>
            <span class="muted">/sys/bus/usb/devices</span>
            <span class="spacer" />
            <el-button size="small" :loading="usbLoading" @click="loadUsb">读取</el-button>
          </div>
          <el-alert v-if="usbErr" type="error" :closable="false" show-icon :title="usbErr" />
          <div v-if="usbLoading && !usbOut" class="sysop-hint">正在读取 USB 设备…</div>
          <div v-else-if="!usbErr && !usbOut" class="sysop-hint">没有检测到 USB 设备。</div>
          <el-table v-if="usbOut" :data="usbOut.rows || []" size="small" class="sysop-table">
            <el-table-column prop="node" label="节点" width="80" />
            <el-table-column label="名称 / 备注" min-width="140">
              <template #default="{ row }">
                <div class="sysop-alias">
                  <span>{{ labelOf('usb', row.node) }}</span>
                  <el-button v-if="canMeta" class="sysop-edit" link size="small" aria-label="编辑名称与备注"
                             @click="openMeta('usb', row.node, row.node)">
                    <el-icon><EditPen /></el-icon>
                  </el-button>
                </div>
                <div v-if="noteOf('usb', row.node)" class="sysop-note">{{ noteOf('usb', row.node) }}</div>
              </template>
            </el-table-column>
            <el-table-column label="VID:PID" min-width="106">
              <template #default="{ row }"><span class="mono">{{ row.vendor_id }}:{{ row.product_id }}</span></template>
            </el-table-column>
            <el-table-column prop="product" label="产品" min-width="120" show-overflow-tooltip />
            <el-table-column v-if="!isPhone" prop="manufacturer" label="厂商" min-width="130" show-overflow-tooltip />
            <el-table-column v-if="!isPhone" prop="bus" label="总线" width="70" />
            <el-table-column v-if="!isPhone" prop="dev" label="设备" width="70" />
            <el-table-column v-if="!isPhone" prop="speed" label="速率" width="80" />
          </el-table>
          <el-empty v-else-if="usbOut" description="没有 USB 设备" :image-size="50" />
        </div>
          </el-tab-pane>


          <el-tab-pane label="4G" name="modem">
            <div class="sysop-card">
              <div class="sysop-card-h">
                <span class="sysop-card-t">4G / 蜂窝</span>
                <span class="muted">模块、SIM 与 APN 拨号</span>
                <span class="spacer" />
                <el-tag v-if="modemOut" disable-transitions size="small" effect="plain" :type="modemTone">
                  {{ modemStateText }}
                </el-tag>
                <el-button size="small" :loading="modemLoading" @click="loadModem">刷新</el-button>
              </div>
              <el-alert v-if="modemErr" type="error" :closable="false" show-icon :title="modemErr" />
              <template v-if="modemOut">
                <el-alert v-if="!(modemOut.modems || []).length" type="info" :closable="false" show-icon
                          :title="modemOut.hint || '没有检测到 4G 模块'" />
                <el-table v-if="(modemOut.modems || []).length" :data="modemOut.modems" size="small"
                          class="sysop-table">
                  <el-table-column label="模块" width="66">
                    <template #default="{ row }"><span class="mono">#{{ row.index }}</span></template>
                  </el-table-column>
                  <el-table-column label="型号" min-width="150" show-overflow-tooltip>
                    <template #default="{ row }">
                      <div>{{ [row.manufacturer, row.model].filter(Boolean).join(' ') || '—' }}</div>
                      <div v-if="row.imei" class="muted small mono">{{ row.imei }}</div>
                    </template>
                  </el-table-column>
                  <el-table-column label="状态" width="106">
                    <template #default="{ row }">
                      <el-tag disable-transitions size="small" effect="plain"
                              :type="row.state === 'connected' ? 'success' : 'info'">
                        {{ modemStateLabel(row.state) }}
                      </el-tag>
                    </template>
                  </el-table-column>
                  <el-table-column label="运营商" min-width="120" show-overflow-tooltip>
                    <template #default="{ row }">{{ row.operator || '—' }}</template>
                  </el-table-column>
                  <el-table-column label="信号" width="86">
                    <template #default="{ row }">
                      <span class="mono">{{ row.signal ? row.signal + '%' : '—' }}</span>
                    </template>
                  </el-table-column>
                  <el-table-column v-if="!isPhone" label="接入" min-width="110" show-overflow-tooltip>
                    <template #default="{ row }">{{ row.access || '—' }}</template>
                  </el-table-column>
                  <el-table-column v-if="!isPhone" label="SIM" min-width="110" show-overflow-tooltip>
                    <template #default="{ row }"><span class="mono">{{ row.sim || '—' }}</span></template>
                  </el-table-column>
                </el-table>

                <div v-if="(modemOut.interfaces || []).length" class="peri-sub">
                  <div class="peri-sub-t">蜂窝网口</div>
                  <el-table :data="modemOut.interfaces" size="small" class="sysop-table">
                    <el-table-column prop="name" label="网口" width="120">
                      <template #default="{ row }"><span class="mono">{{ row.name }}</span></template>
                    </el-table-column>
                    <el-table-column prop="state" label="状态" width="110" />
                    <el-table-column label="IP" min-width="140">
                      <template #default="{ row }"><span class="mono">{{ row.ip || '—' }}</span></template>
                    </el-table-column>
                  </el-table>
                </div>

                <el-form ref="modemFormRef" :model="modemForm" :rules="modemRules"
                         class="peri-form" label-width="76px" @submit.prevent="connectModem">
                  <div class="peri-form-t">拨号配置</div>
                  <el-form-item label="APN" prop="apn">
                    <el-input v-model="modemForm.apn" placeholder="如 cmnet / 3gnet / internet" clearable />
                  </el-form-item>
                  <el-form-item label="用户名">
                    <el-input v-model="modemForm.username" placeholder="通常留空" clearable />
                  </el-form-item>
                  <el-form-item label="密码">
                    <el-input v-model="modemForm.password" type="password" show-password
                              :placeholder="modemOut.profile && modemOut.profile.has_password
                                ? '已保存，留空保持不变' : '通常留空'" />
                  </el-form-item>
                  <el-form-item>
                    <el-button :disabled="!canControl" :loading="modemSaving" @click="saveModem">保存配置</el-button>
                    <el-button type="primary" :loading="modemConnecting"
                               :disabled="!canControl || !(modemOut.modems || []).length"
                               @click="connectModem">拨号</el-button>
                    <el-button :disabled="!canControl || !(modemOut.modems || []).length"
                               @click="disconnectModem">断开</el-button>
                  </el-form-item>
                </el-form>
                <div class="dp-hint">
                  APN 配置保存在设备的 <span class="mono">rtunnel-modem.json</span>（0600）；
                  拨号走 ModemManager，需要 <span class="mono">device.sysop.write</span> 与 root。
                </div>
              </template>
            </div>
          </el-tab-pane>

          <el-tab-pane label="Wi-Fi" name="wifi">
            <div class="sysop-card">
              <div class="sysop-card-h">
                <span class="sysop-card-t">Wi-Fi</span>
                <span class="muted">wpa_supplicant 状态、扫描与连接</span>
                <span class="spacer" />
                <el-select v-model="wifiForm.iface" size="small" class="w-iface" placeholder="自动" clearable>
                  <el-option v-for="i in (wifiOut && wifiOut.interfaces) || []" :key="i.name"
                             :label="i.name" :value="i.name" />
                </el-select>
                <el-button size="small" :loading="wifiScanning"
                           :disabled="!(wifiOut && (wifiOut.interfaces || []).length)"
                           @click="scanWifi">扫描</el-button>
                <el-button size="small" :loading="wifiLoading" @click="loadWifi">刷新</el-button>
              </div>
              <el-alert v-if="wifiErr" type="error" :closable="false" show-icon :title="wifiErr" />
              <template v-if="wifiOut">
                <el-alert v-if="!(wifiOut.interfaces || []).length" type="info" :closable="false" show-icon
                          title="没有检测到无线网卡（/sys/class/net 下没有 wireless 接口）。接上模块或启用无线后刷新即可。" />
                <el-descriptions v-else :column="isPhone ? 1 : 3" border size="small">
                  <el-descriptions-item label="接口">{{ wifiIface ? wifiIface.name : '—' }}</el-descriptions-item>
                  <el-descriptions-item label="链路">
                    <el-tag disable-transitions size="small" :type="wifiLinkTag.type" effect="plain">
                      {{ wifiLinkTag.text }}
                    </el-tag>
                  </el-descriptions-item>
                  <el-descriptions-item label="SSID">{{ (wifiIface && wifiIface.ssid) || '—' }}</el-descriptions-item>
                  <el-descriptions-item label="IP">
                    <span class="mono">{{ (wifiIface && wifiIface.ip) || '—' }}</span>
                  </el-descriptions-item>
                  <el-descriptions-item label="信号">{{ wifiSignalText }}</el-descriptions-item>
                  <el-descriptions-item label="BSSID">
                    <span class="mono">{{ (wifiIface && wifiIface.bssid) || '—' }}</span>
                  </el-descriptions-item>
                </el-descriptions>

                <el-table v-if="wifiScanRows.length" :data="wifiScanRows" size="small" class="sysop-table">
                  <el-table-column label="SSID" min-width="150" show-overflow-tooltip>
                    <template #default="{ row }">
                      <span>{{ row.ssid || '（隐藏网络）' }}</span>
                    </template>
                  </el-table-column>
                  <el-table-column label="信号" width="96">
                    <template #default="{ row }">{{ row.signal }} dBm</template>
                  </el-table-column>
                  <el-table-column label="频段" width="88">
                    <template #default="{ row }">{{ freqBand(row.freq) }}</template>
                  </el-table-column>
                  <el-table-column v-if="!isPhone" label="加密" min-width="130" show-overflow-tooltip>
                    <template #default="{ row }">{{ wifiSecurity(row.flags) }}</template>
                  </el-table-column>
                  <el-table-column label="操作" width="76" align="right">
                    <template #default="{ row }">
                      <el-button link type="primary" size="small" @click="pickSsid(row)">选用</el-button>
                    </template>
                  </el-table-column>
                </el-table>
                <div v-if="wifiOut.text" class="sysop-hint">{{ wifiOut.text }}</div>

                <el-form ref="wifiFormRef" :model="wifiForm" :rules="wifiRules"
                         class="peri-form" label-width="66px" @submit.prevent="connectWifi">
                  <div class="peri-form-t">连接</div>
                  <el-form-item label="SSID" prop="ssid">
                    <el-input v-model="wifiForm.ssid" placeholder="可手填，或从扫描结果点「选用」" clearable />
                  </el-form-item>
                  <el-form-item label="密码">
                    <el-input v-model="wifiForm.psk" type="password" show-password
                              placeholder="留空 = 开放网络" />
                  </el-form-item>
                  <el-form-item>
                    <el-button type="primary" :disabled="!canControl" :loading="wifiSaving"
                               @click="connectWifi">连接</el-button>
                    <el-button :disabled="!canControl" @click="disconnectWifi">断开</el-button>
                  </el-form-item>
                </el-form>
                <div class="dp-hint">
                  连接会写入 wpa_supplicant 配置（重启后保持）；需要
                  <span class="mono">device.sysop.write</span> 与 root。扫描结果里被隐藏的 SSID 显示为「隐藏网络」。
                </div>
              </template>
            </div>
          </el-tab-pane>

          <el-tab-pane label="蓝牙" name="ble">
            <div class="sysop-card">
              <div class="sysop-card-h">
                <span class="sysop-card-t">蓝牙 / BLE</span>
                <span class="muted">BlueZ 适配器、电源与周边设备扫描</span>
                <span class="spacer" />
                <el-select v-model="bleForm.hci" size="small" class="w-iface" placeholder="自动" clearable>
                  <el-option v-for="a in bleAdapters" :key="a.hci" :label="a.hci" :value="a.hci" />
                </el-select>
                <el-switch v-model="blePower" :disabled="!canControl || !bleAdapters.length"
                           :loading="bleSaving" inline-prompt active-text="开" inactive-text="关"
                           @change="toggleBle" />
                <el-button size="small" :loading="bleScanning" :disabled="!bleAdapters.length || !blePower"
                           @click="scanBle">扫描</el-button>
                <el-button size="small" :loading="bleLoading" @click="loadBle">刷新</el-button>
              </div>
              <el-alert v-if="bleErr" type="error" :closable="false" show-icon :title="bleErr" />
              <template v-if="bleOut">
                <el-alert v-if="!bleAdapters.length" type="info" :closable="false" show-icon
                          title="没有检测到蓝牙适配器（/sys/class/bluetooth 为空）。接上模块后刷新即可。" />
                <el-descriptions v-else :column="isPhone ? 1 : 2" border size="small">
                  <el-descriptions-item label="适配器">
                    <span class="mono">{{ bleCurrent ? bleCurrent.hci : '—' }}</span>
                  </el-descriptions-item>
                  <el-descriptions-item label="地址">
                    <span class="mono">{{ (bleCurrent && bleCurrent.address) || '—' }}</span>
                  </el-descriptions-item>
                  <el-descriptions-item label="名称">{{ (bleCurrent && bleCurrent.name) || '—' }}</el-descriptions-item>
                  <el-descriptions-item label="电源">
                    <el-tag disable-transitions size="small" effect="plain" :type="blePower ? 'success' : 'info'">
                      {{ blePower ? '已开启' : '已关闭' }}
                    </el-tag>
                  </el-descriptions-item>
                </el-descriptions>

                <el-table v-if="bleDevices.length" :data="bleDevices" size="small" class="sysop-table">
                  <el-table-column label="名称" min-width="150" show-overflow-tooltip>
                    <template #default="{ row }">{{ row.name || '—' }}</template>
                  </el-table-column>
                  <el-table-column label="地址" min-width="150">
                    <template #default="{ row }"><span class="mono">{{ row.address }}</span></template>
                  </el-table-column>
                  <el-table-column label="RSSI" width="90">
                    <template #default="{ row }">{{ row.rssi ? row.rssi + ' dBm' : '—' }}</template>
                  </el-table-column>
                </el-table>
                <el-empty v-else-if="bleScanning" description="正在扫描 6 秒…" :image-size="36" />
                <div v-if="bleOut.text" class="sysop-hint">{{ bleOut.text }}</div>
                <div class="dp-hint">
                  关闭电源后扫描按钮不可用；扫描会占用适配器约 6 秒。配对与绑定不在本页，避免误改系统蓝牙配置。
                </div>
              </template>
            </div>
          </el-tab-pane>

          <el-tab-pane label="I2C" name="i2c">
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">I2C</span>
            <span class="muted">总线列表与地址扫描，用于确认外设是否在线</span>
            <span class="spacer" />
            <el-button size="small" :loading="i2cLoading" @click="loadI2c">刷新</el-button>
          </div>
          <AsyncState compact :loading="i2cLoading" :error="i2cErr"
                      :empty="!i2cBuses.length"
                      :empty-text="i2cOut ? '没有 I2C 总线' : '设备没有返回 I2C 信息'"
                      empty-hint="确认内核已加载 i2c-dev"
                      @retry="loadI2c">
          <el-table :data="i2cBuses" size="small" class="sysop-table">
            <el-table-column label="总线" width="76">
              <template #default="{ row }"><span class="mono">i2c-{{ row.bus }}</span></template>
            </el-table-column>
            <el-table-column label="适配器" min-width="150" show-overflow-tooltip>
              <template #default="{ row }">{{ row.name || '—' }}</template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="节点" min-width="120">
              <template #default="{ row }">
                <span v-if="row.dev" class="mono">{{ row.dev }}</span>
                <span v-else class="muted">未创建 /dev 节点</span>
              </template>
            </el-table-column>
            <el-table-column label="地址" min-width="200">
              <template #default="{ row }">
                <div v-if="i2cScan[row.bus] && i2cScan[row.bus].length" class="i2c-addrs">
                  <el-tag v-for="a in i2cScan[row.bus]" :key="a.hex" size="small"
                          :type="a.busy ? 'info' : 'success'" effect="plain"
                          :title="a.busy ? '地址已被驱动占用' : '扫描到设备'">
                    0x{{ a.hex }}
                  </el-tag>
                </div>
                <span v-else-if="i2cScan[row.bus]" class="muted small">无设备应答</span>
                <span v-else class="muted small">—</span>
              </template>
            </el-table-column>
            <el-table-column label="操作" :width="isPhone ? 80 : 92" align="right">
              <template #default="{ row }">
                <el-button link type="primary" size="small" :loading="i2cScanning === row.bus"
                           :disabled="!i2cOut.tool" @click="scanI2c(row.bus)">扫描</el-button>
              </template>
            </el-table-column>
          </el-table>
          </AsyncState>
          <div v-if="i2cOut && !i2cOut.tool" class="sysop-hint">
            设备没有 i2cdetect；安装 i2c-tools 后可以扫描地址。
          </div>
        </div>
          </el-tab-pane>

          <el-tab-pane label="SPI" name="spi">
        <div class="sysop-card">
          <div class="sysop-card-h">
            <span class="sysop-card-t">SPI</span>
            <span class="muted">/sys/class/spidev 下的设备节点</span>
            <span class="spacer" />
            <span class="muted small">{{ (spiOut && spiOut.masters || []).length }} 个控制器</span>
            <el-button size="small" :loading="spiLoading" @click="loadSpi">读取</el-button>
          </div>
          <AsyncState compact :loading="spiLoading" :error="spiErr"
                      :empty="!((spiOut && spiOut.devices) || []).length"
                      :empty-text="spiOut ? '没有 spidev 节点' : '设备没有返回 SPI 信息'"
                      empty-hint="内核未导出 spidev 或没接外设"
                      @retry="loadSpi">
          <el-table :data="spiOut.devices" size="small" class="sysop-table">
            <el-table-column label="节点" min-width="130">
              <template #default="{ row }"><span class="mono">{{ row.node }}</span></template>
            </el-table-column>
            <el-table-column label="总线 / 片选" width="120">
              <template #default="{ row }">
                <span class="mono">bus {{ row.bus }} · cs {{ row.cs < 0 ? '—' : row.cs }}</span>
              </template>
            </el-table-column>
            <el-table-column v-if="!isPhone" label="modalias" min-width="160" show-overflow-tooltip>
              <template #default="{ row }"><span class="mono">{{ row.modalias || '—' }}</span></template>
            </el-table-column>
          </el-table>
          </AsyncState>
        </div>
          </el-tab-pane>
        </el-tabs>
      </el-tab-pane>
    </el-tabs>

    <!-- 条目名称与备注 -->
    <el-dialog v-model="editDlg.open" title="名称与备注" width="440px" append-to-body>
      <el-form label-width="72px">
        <el-form-item label="对象"><span class="mono">{{ editDlg.scope }} / {{ editDlg.raw }}</span></el-form-item>
        <el-form-item label="名称">
          <el-input v-model="editDlg.name" maxlength="40" show-word-limit placeholder="留空则显示原始标识" />
        </el-form-item>
        <el-form-item label="备注">
          <el-input v-model="editDlg.note" type="textarea" :rows="3" maxlength="400" show-word-limit
                    placeholder="例如：接门磁、上联交换机、临时调试用" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="editDlg.open = false">取消</el-button>
        <el-button type="primary" :loading="editDlg.saving" @click="saveMeta">保存</el-button>
      </template>
    </el-dialog>

    <!-- 添加地址 -->
    <el-dialog v-model="addrDlg.open" title="添加地址" width="440px" append-to-body>
      <el-form ref="addrFormRef" :model="addrDlg" :rules="addrRules" label-width="72px">
        <el-form-item label="接口" prop="ifname">
          <el-input v-model="addrDlg.ifname" placeholder="例如 eth0" />
        </el-form-item>
        <el-form-item label="地址" prop="cidr">
          <el-input v-model="addrDlg.cidr" placeholder="例如 192.168.1.20/24">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.addr.add_addr" :devid="devid"
                        :values="addrAiValues" :context="netAiContext" focus="cidr"
                        @apply="applyAddrAssist" />
            </template>
          </el-input>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="addrDlg.open = false">取消</el-button>
        <AiAssist v-if="aiReady" mode="form" form-key="sysop.addr.add_addr" :devid="devid"
                  :values="addrAiValues" :context="netAiContext" @apply="applyAddrAssist" />
        <el-button type="primary" :loading="addrDlg.saving" @click="submitAddr">添加</el-button>
      </template>
    </el-dialog>

    <!-- 地址配置 -->
    <el-dialog v-model="netDlg.open" :title="netDlg.mode === 'dhcp' ? '改为 DHCP' : '静态地址'" width="500px" append-to-body>
      <template #header>
        <span>{{ netDlg.mode === 'dhcp' ? '改为 DHCP' : '静态地址' }}</span>
        <el-tag v-if="aiReady" size="small" class="ai-fill-tag">✦ AI 可填</el-tag>
      </template>
      <el-alert type="warning" :closable="false" show-icon
                title="改的是设备上正在使用的接口；如果这条链路同时承载管理通道，连接会中断。窗口内没点「保留」会自动回滚。" />
      <el-form ref="netFormRef" :model="netDlg" :rules="netRules" label-width="96px" class="dlg-form">
        <el-form-item label="接口">
          <span class="mono">{{ netDlg.ifname }}</span>
        </el-form-item>
        <el-form-item label="方式">
          <el-radio-group v-model="netDlg.mode">
            <el-radio-button value="static">静态</el-radio-button>
            <el-radio-button value="dhcp">DHCP</el-radio-button>
          </el-radio-group>
        </el-form-item>
        <template v-if="netDlg.mode === 'static'">
          <el-form-item label="地址/前缀" prop="cidr">
            <el-input v-model="netDlg.cidr" placeholder="192.168.1.20/24">
              <template v-if="aiReady" #suffix>
                <AiAssist mode="field" :form-key="netAiKey" :devid="devid"
                          :values="netAiValues" :context="netAiContext"
                          focus="cidr" @apply="applyNetAssist" />
              </template>
            </el-input>
          </el-form-item>
          <el-form-item label="网关" prop="gateway">
            <el-input v-model="netDlg.gateway" placeholder="192.168.1.1（可留空）">
              <template v-if="aiReady" #suffix>
                <AiAssist mode="field" :form-key="netAiKey" :devid="devid"
                          :values="netAiValues" :context="netAiContext"
                          focus="gateway" @apply="applyNetAssist" />
              </template>
            </el-input>
          </el-form-item>
          <el-form-item label="DNS" prop="dns">
            <el-input v-model="netDlg.dns" placeholder="223.5.5.5 1.1.1.1（可留空，空格分隔）">
              <template v-if="aiReady" #suffix>
                <AiAssist mode="field" :form-key="netAiKey" :devid="devid"
                          :values="netAiValues" :context="netAiContext"
                          focus="dns" @apply="applyNetAssist" />
              </template>
            </el-input>
          </el-form-item>
        </template>
        <el-form-item label="回滚窗口">
          <el-input-number v-model="netDlg.rollback" :min="0" :max="900" :step="30" controls-position="right" />
          <AiAssist v-if="aiReady" mode="field" class="ai-inline" :form-key="netAiKey"
                    :devid="devid" :values="netAiValues" :context="netAiContext"
                    focus="rollback" @apply="applyNetAssist" />
          <span class="unit">秒（0 = 不回滚）</span>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="netDlg.open = false">取消</el-button>
        <AiAssist v-if="aiReady" mode="form" :form-key="netAiKey" :devid="devid"
                  :values="netAiValues" :context="netAiContext" @apply="applyNetAssist" />
        <el-button type="primary" :loading="netDlg.saving" @click="submitNet">应用</el-button>
      </template>
    </el-dialog>

    <!-- 添加路由 -->
    <el-dialog v-model="routeDlg.open" title="添加路由" width="480px" append-to-body>
      <el-alert type="info" :closable="false" show-icon
                title="路由是临时生效，重启后恢复；要持久化请把网关写进静态地址配置。" />
      <el-form ref="routeFormRef" :model="routeDlg" :rules="routeRules" label-width="88px" class="dlg-form">
        <el-form-item label="目标" prop="dst">
          <el-input v-model="routeDlg.dst" placeholder="default 或 10.0.0.0/8">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.network.route_add" :devid="devid"
                        :values="routeAiValues" :context="netAiContext" focus="dst"
                        @apply="applyRouteAssist" />
            </template>
          </el-input>
        </el-form-item>
        <el-form-item label="网关" prop="via">
          <el-input v-model="routeDlg.via" placeholder="下一跳 IP（直连路由可留空）">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.network.route_add" :devid="devid"
                        :values="routeAiValues" :context="netAiContext" focus="via"
                        @apply="applyRouteAssist" />
            </template>
          </el-input>
        </el-form-item>
        <el-form-item label="出口接口" prop="dev">
          <el-input v-model="routeDlg.dev" placeholder="eth0">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.network.route_add" :devid="devid"
                        :values="routeAiValues" :context="netAiContext" focus="dev"
                        @apply="applyRouteAssist" />
            </template>
          </el-input>
        </el-form-item>
        <el-form-item label="metric" prop="metric">
          <el-input v-model="routeDlg.metric" placeholder="可留空">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.network.route_add" :devid="devid"
                        :values="routeAiValues" :context="netAiContext" focus="metric"
                        @apply="applyRouteAssist" />
            </template>
          </el-input>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="routeDlg.open = false">取消</el-button>
        <AiAssist v-if="aiReady" mode="form" form-key="sysop.network.route_add" :devid="devid"
                  :values="routeAiValues" :context="netAiContext" @apply="applyRouteAssist" />
        <el-button type="primary" :loading="routeDlg.saving" @click="submitRoute">添加</el-button>
      </template>
    </el-dialog>

    <!-- 接口改名 -->
    <el-dialog v-model="renameDlg.open" title="接口改名" width="440px" append-to-body>
      <el-alert type="warning" :closable="false" show-icon
                title="改名会影响依赖该接口名称的配置（防火墙、DHCP、脚本），确认后立即生效；接口处于启用状态时需先停用。" />
      <el-form ref="renameFormRef" :model="renameDlg" :rules="renameRules" label-width="88px" class="dlg-form">
        <el-form-item label="原接口" prop="ifname">
          <el-input v-model="renameDlg.ifname" placeholder="例如 eth0" />
        </el-form-item>
        <el-form-item label="新名称" prop="name">
          <el-input v-model="renameDlg.name" maxlength="15" show-word-limit placeholder="最长 15 个字符">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.network.iface_rename" :devid="devid"
                        :values="renameAiValues" :context="netAiContext" focus="name"
                        @apply="applyRenameAssist" />
            </template>
          </el-input>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="renameDlg.open = false">取消</el-button>
        <AiAssist v-if="aiReady" mode="form" form-key="sysop.network.iface_rename" :devid="devid"
                  :values="renameAiValues" :context="netAiContext" @apply="applyRenameAssist" />
        <el-button type="primary" :loading="renameDlg.saving" @click="submitRename">改名</el-button>
      </template>
    </el-dialog>

    <!-- core_pattern -->
    <el-dialog v-model="coreDlg.open" title="崩溃转储设置" width="520px" append-to-body>
      <el-alert type="warning" :closable="false" show-icon
                title="core_pattern 决定转储写到哪里；以 | 开头表示交给管道程序处理，改错会丢失转储。" />
      <el-form label-width="104px" class="dlg-form">
        <el-form-item label="常用模板">
          <el-select v-model="coreDlg.preset" placeholder="选择一个模板" @change="applyCorePreset">
            <el-option label="本地 core.%e.%p" value="core.%e.%p" />
            <el-option label="写入 /var/crash" value="/var/crash/core.%e.%p" />
            <el-option label="systemd-coredump 管道"
                       value="|/usr/lib/systemd/systemd-coredump %P %u %g %s %t %c %h" />
          </el-select>
        </el-form-item>
        <el-form-item label="core_pattern">
          <el-input v-model="coreDlg.pattern" maxlength="128" show-word-limit placeholder="core.%e.%p">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.core.core_pattern" :devid="devid"
                        :values="coreAiValues" :context="coreAiContext" focus="pattern"
                        @apply="applyCoreAssist" />
            </template>
          </el-input>
        </el-form-item>
        <el-form-item label="core_uses_pid">
          <el-switch v-model="coreDlg.usesPid" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="coreDlg.open = false">取消</el-button>
        <AiAssist v-if="aiReady" mode="form" form-key="sysop.core.core_pattern" :devid="devid"
                  :values="coreAiValues" :context="coreAiContext" @apply="applyCoreAssist" />
        <el-button type="primary" :loading="coreDlg.saving" @click="saveCore">保存</el-button>
      </template>
    </el-dialog>

    <!-- rlimit -->
    <el-dialog v-model="rlimitDlg.open" title="调整资源限制" width="440px" append-to-body>
      <el-alert type="info" :closable="false" show-icon
                title="只对目标进程生效，进程重启后恢复；提高硬限制需要 CAP_SYS_RESOURCE。" />
      <el-form label-width="96px" class="dlg-form">
        <el-form-item label="进程">
          <span class="mono">pid {{ rlimitDlg.pid }}</span>
          <span class="muted"> · {{ rlimitDlg.comm }}</span>
        </el-form-item>
        <el-form-item label="项目"><span>{{ rlimitDlg.item }}</span></el-form-item>
        <el-form-item label="软限制">
          <el-input v-model="rlimitDlg.soft" placeholder="数字或 unlimited">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.rlimit.rlimit_set" :devid="devid"
                        :values="rlimitAiValues" :context="rlimitAiContext" focus="soft"
                        @apply="applyRlimitAssist" />
            </template>
          </el-input>
        </el-form-item>
        <el-form-item label="硬限制">
          <el-input v-model="rlimitDlg.hard" placeholder="数字或 unlimited">
            <template v-if="aiReady" #suffix>
              <AiAssist mode="field" form-key="sysop.rlimit.rlimit_set" :devid="devid"
                        :values="rlimitAiValues" :context="rlimitAiContext" focus="hard"
                        @apply="applyRlimitAssist" />
            </template>
          </el-input>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="rlimitDlg.open = false">取消</el-button>
        <AiAssist v-if="aiReady" mode="form" form-key="sysop.rlimit.rlimit_set" :devid="devid"
                  :values="rlimitAiValues" :context="rlimitAiContext" @apply="applyRlimitAssist" />
        <el-button type="primary" :loading="rlimitDlg.saving" @click="saveRlimit">保存</el-button>
      </template>
    </el-dialog>

  </div>
</template>

<script setup>
import { computed, defineAsyncComponent, onMounted, onUnmounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { ArrowDown, EditPen, MoreFilled } from '@element-plus/icons-vue'
import { Api } from '@/shared/api.js'
import { can } from '@/shared/store.js'
import { useRouter } from 'vue-router'
import AsyncState from '@/components/AsyncState.vue'
import { useBreakpoint } from '@/shared/useBreakpoint.js'
import { bytes, copyText, time } from '@/shared/utils.js'
import AiAssist from '@/components/AiAssist.vue'
import { applyAssist, noteAssistSubmit } from '@/shared/ai-assist.js'

// 设备管理是系统运维的一部分；页面较大，进到「设备」分组才加载
const DevicePanel = defineAsyncComponent(() => import('@/components/DevicePanel.vue'))

const props = defineProps({
  devid: { type: String, required: true },
  // 本地页没有 relay 的元数据库，名称/备注只在管理台开放
  isLocal: { type: Boolean, default: false },
  // 从概览的「外设调试」直接落到外设页
  initialCat: { type: String, default: '' },
  // 外设分组深链（串口 / i2c / wifi …），命令面板用
  initialPeri: { type: String, default: '' },
  // 串口清单来自 sysinfo.serial，避免为了一个列表再打一次 sysop
  serial: { type: Array, default: () => [] },
  // agent 允许打开的串口（caps.allow_tty）：没配置过的也列出来，标成「可打开」
  allowTty: { type: Array, default: () => [] },
  agentVersion: { type: String, default: '' },
  caps: { type: Object, default: () => ({}) },
})
const emit = defineEmits(['caps', 'refresh', 'cat', 'peri'])

const { isPhone } = useBreakpoint()
const router = useRouter()
const cat = ref(props.initialCat || 'host')
watch(() => props.initialCat, (v) => { if (v) cat.value = v })
// 分组切到哪，URL 就跟到哪：刷新、分享链接、命令面板深链都靠它
watch(cat, (v) => emit('cat', v))
const loaded = reactive({ diag: false, sysdiag: false, limits: false, fw: false, net: false, users: false, dev: false })

const info = ref(null)
const infoLoading = ref(false)
const infoErr = ref('')

const straceForm = reactive({ pid: '', seconds: 5, lines: 200, filter: '' })
const straceOut = ref(null)
const straceLoading = ref(false)
const straceErr = ref('')

const coreOut = ref(null)
const coreLoading = ref(false)
const coreErr = ref('')

const limitsForm = reactive({ pid: '' })
const limitsOut = ref(null)
const limitsLoading = ref(false)
const limitsErr = ref('')

const fwOut = ref(null)
const fwLoading = ref(false)
const fwErr = ref('')

const ipScope = ref('addr')
const ipOut = ref(null)
const ipLoading = ref(false)
const ipErr = ref('')

const pingForm = reactive({ host: '', count: 4 })
const pingOut = ref(null)
const pingLoading = ref(false)
const pingErr = ref('')

const usersOut = ref(null)
const usersLoading = ref(false)
const usersErr = ref('')

const usbOut = ref(null)
const usbLoading = ref(false)

// 外设：I2C 总线与地址扫描、SPI 节点。扫描结果按 bus 缓存，翻来翻去不用重扫。
const i2cOut = ref(null)
const i2cLoading = ref(false)
const i2cErr = ref('')
const i2cScan = reactive({})
const i2cScanning = ref(-1)
const spiOut = ref(null)
const spiLoading = ref(false)
const spiErr = ref('')
const i2cBuses = computed(() => (i2cOut.value && i2cOut.value.buses) || [])

const serialRows = computed(() => {
  const rows = (props.serial || []).map((s) => ({
    path: s.path,
    alias: s.alias || '',
    baud: Number(s.baud) || 115200,
    data_bits: Number(s.data_bits) || 8,
    parity: s.parity || 'N',
    stop_bits: Number(s.stop_bits) || 1,
    state: s.enabled ? 'on' : 'off',
    rx: Number(s.rx) || 0,
    tx: Number(s.tx) || 0,
  }))
  const seen = new Set(rows.map((r) => r.path))
  for (const path of props.allowTty || []) {
    if (!path || seen.has(path)) continue
    seen.add(path)
    rows.push({
      path, alias: '', baud: 115200, data_bits: 8, parity: 'N', stop_bits: 1,
      state: 'allowed', rx: 0, tx: 0,
    })
  }
  return rows
})

function serialStateText(state) {
  if (state === 'on') return '已启用'
  if (state === 'off') return '已停用'
  return '可打开'
}
function serialTone(state) {
  if (state === 'on') return 'success'
  if (state === 'off') return 'info'
  return ''
}

function openSerial(row) {
  if (props.isLocal) return
  const alias = row.alias || String(row.path).split('/').pop()
  router.push('/tty/' + encodeURIComponent(props.devid) + '/' + encodeURIComponent(alias))
}
const usbErr = ref('')

const gpioOut = ref(null)
const gpioLoading = ref(false)
const gpioErr = ref('')
const chipTableRef = ref(null)
const expandedChips = ref([])          // 已展开的 gpiochip 名
const lineData = reactive({})          // chip 名 -> { loading, err, rows }
const drafts = reactive({})            // 引脚号 -> { direction, valueBool, activeLow, drive }
const savingNum = ref(0)

// 外设分组：串口 / GPIO / USB / 4G / Wi-Fi / 蓝牙 / I2C / SPI。
// 4G、Wi-Fi、蓝牙没有实物时也保留完整配置界面，只是状态显示「未检测到」。
const peri = ref(props.initialPeri || 'serial')
watch(() => props.initialPeri, (v) => { if (v) peri.value = v })
watch(peri, (v) => { if (cat.value === 'dev') emit('peri', v) })

const wifiForm = reactive({ iface: '', ssid: '', psk: '' })
const wifiOut = ref(null)
const wifiLoading = ref(false)
const wifiScanning = ref(false)
const wifiSaving = ref(false)
const wifiErr = ref('')
const wifiFormRef = ref(null)
const wifiRules = { ssid: [{ required: true, message: '填写或从扫描结果选用 SSID', trigger: 'blur' }] }

const modemForm = reactive({ apn: '', username: '', password: '' })
const modemOut = ref(null)
const modemLoading = ref(false)
const modemConnecting = ref(false)
const modemSaving = ref(false)
const modemErr = ref('')
const modemFormRef = ref(null)
const modemRules = { apn: [{ required: true, message: 'APN 不能为空', trigger: 'blur' }] }

const bleForm = reactive({ hci: '' })
const bleOut = ref(null)
const bleLoading = ref(false)
const bleScanning = ref(false)
const bleSaving = ref(false)
const bleErr = ref('')
const blePower = ref(false)

// ---------------------------------------------------------------- 系统诊断

const diagGroups = [
  {
    label: '系统',
    items: [
      { id: 'uname', label: 'uname -a' },
      { id: 'uptime', label: 'uptime' },
      { id: 'timedate', label: 'timedatectl' },
      { id: 'units_failed', label: 'systemctl --failed' },
      { id: 'units_running', label: '运行中的 service' },
      { id: 'modules', label: '内核模块（lsmod）' },
      { id: 'cmdline', label: '内核启动参数' },
      { id: 'kernel_taint', label: '内核 taint 标记' },
    ],
  },
  {
    label: '内核与日志',
    items: [
      { id: 'dmesg', label: 'dmesg（可按关键字过滤）' },
      { id: 'journal', label: 'journalctl 最近日志' },
      { id: 'interrupts', label: '中断统计（/proc/interrupts）' },
      { id: 'softirqs', label: '软中断（/proc/softirqs）' },
      { id: 'thermal', label: '温区与风扇' },
      { id: 'sensors', label: 'lm-sensors' },
    ],
  },
  {
    label: '进程与负载',
    items: [
      { id: 'ps', label: '进程列表（ps）' },
      { id: 'top', label: 'top 快照' },
      { id: 'vmstat', label: 'vmstat 1 3' },
    ],
  },
  {
    label: '存储',
    items: [
      { id: 'df', label: '磁盘占用（df -h）' },
      { id: 'df_inode', label: 'inode 占用（df -i）' },
      { id: 'lsblk', label: '块设备（lsblk）' },
      { id: 'mounts', label: '挂载表（/proc/mounts）' },
      { id: 'iostat', label: '磁盘 IO（iostat）' },
    ],
  },
  {
    label: '网络',
    items: [
      { id: 'sockets', label: '监听端口（ss/netstat）' },
      { id: 'dns', label: '域名解析测试' },
      { id: 'traceroute', label: '路由追踪' },
      { id: 'ethtool', label: '网卡驱动与统计（ethtool）' },
      { id: 'iw', label: '无线接口（iw dev）' },
    ],
  },
  {
    label: '硬件',
    items: [
      { id: 'lspci', label: 'PCI 设备（lspci）' },
      { id: 'lsusb', label: 'USB 设备（lsusb）' },
      { id: 'cpuinfo', label: 'CPU 信息（/proc/cpuinfo）' },
      { id: 'meminfo', label: '内存信息（/proc/meminfo）' },
    ],
  },
]
const diagForm = reactive({ cmd: 'dmesg', host: '', ifname: '', lines: 200, pattern: '' })
const diagOut = ref(null)
const diagLoading = ref(false)
const diagErr = ref('')
const diagNeedsHost = computed(() => diagForm.cmd === 'dns' || diagForm.cmd === 'traceroute')
const diagNeedsIface = computed(() => diagForm.cmd === 'ethtool')
const diagNeedsLines = computed(() => diagForm.cmd === 'dmesg' || diagForm.cmd === 'journal')

const sysinfo = ref(null)
const sysinfoLoading = ref(false)
const sysinfoErr = ref('')

function memUsed() {
  const m = sysinfo.value && sysinfo.value.mem
  if (!m || !m.total_kb) return 0
  return (m.total_kb - (m.avail_kb || m.free_kb || 0)) * 1024
}

function onDiagCmd(v) {
  if (v === 'sysinfo') loadSysinfo()
}

async function loadSysinfo() {
  sysinfoLoading.value = true
  sysinfo.value = await call('diag', { cmd: 'sysinfo' }, sysinfoErr)
  sysinfoLoading.value = false
}

async function runDiag() {
  noteAssistSubmit('sysop.diag.diag_cmd', diagForm)
  const params = { cmd: diagForm.cmd }
  if (diagNeedsHost.value) params.host = (diagForm.host || '').trim()
  if (diagNeedsIface.value) params.ifname = (diagForm.ifname || '').trim()
  if (diagNeedsLines.value) {
    params.lines = diagForm.lines
    params.pattern = (diagForm.pattern || '').trim()
  }
  diagLoading.value = true
  diagOut.value = await call('diag', params, diagErr)
  diagLoading.value = false
}

// ---------------------------------------------------------------- 地址配置

const netCfg = ref(null)
const netCfgLoading = ref(false)
const netCfgErr = ref('')
const applyPending = reactive({ active: false, ifname: '', left: 0 })
let applyTimer = null

const netFormRef = ref(null)
const netDlg = reactive({
  open: false, ifname: '', mode: 'static', cidr: '', gateway: '', dns: '', rollback: 120, saving: false,
})
const routeFormRef = ref(null)
const routeDlg = reactive({ open: false, dst: '', via: '', dev: '', metric: '', saving: false })

// 本地页没有模型配置（也连不到 relay 的 AI 代理），不显示魔法入口
const aiReady = computed(() => !props.isLocal)

// 静态 / DHCP 是两张表：提示词和字段定义分别在库里
const netAiKey = computed(() =>
  netDlg.mode === 'dhcp' ? 'sysop.network.net_dhcp' : 'sysop.network.net_static')
const netAiValues = computed(() => ({
  cidr: netDlg.cidr,
  gateway: netDlg.gateway,
  dns: netDlg.dns,
  rollback: String(netDlg.rollback),
}))
// 上下文只带页面已经取到的数据，AI 不额外发查询
const netAiNeighbors = ref([])
// 邻居表是这个网段“已经有人用”的唯一证据；打开弹窗时顺手取一次，取不到就不带
async function loadAiNeighbors() {
  netAiNeighbors.value = []
  if (props.isLocal) return
  const err = { value: '' }
  const d = await call('ip', { scope: 'neigh' }, err)
  const rows = (d && d.rows) || []
  netAiNeighbors.value = rows
    .map((r) => ({ ip: r.ip, dev: r.dev }))
    .filter((r) => r.ip)
    .slice(0, 80)
}

const netAiContext = computed(() => {
  const cfg = netCfg.value || {}
  return {
    ifname: netDlg.ifname,
    backend: cfg.backend,
    backend_name: cfg.backend_name,
    persistent: cfg.persistent,
    nameservers: cfg.nameservers || [],
    neighbors: netAiNeighbors.value,
    interfaces: (cfg.interfaces || []).map((i) => ({
      ifname: i.ifname,
      addresses: i.addresses,
      method: i.method,
      gateway: i.gateway,
      dns: i.dns,
    })),
    default_routes: cfg.default_routes || [],
  }
})

function applyNetAssist(r) {
  const { applied } = applyAssist(netDlg, r, { ints: ['rollback'], clamp: { rollback: [0, 900] } })
  if (applied) ElMessage.success('已填入建议值，核对后点「应用」')
}

// ---------------------------------------------------------------- 其余表单的 AI 辅助
// 字段定义、提示词、示例句子都在提示词库（/api/v1/ai/forms）里，
// 这里只做三件事：把当前值给出去、把页面已取到的数据当上下文、把结果写回模型。
const addrAiValues = computed(() => ({ ifname: addrDlg.ifname, cidr: addrDlg.cidr }))
function applyAddrAssist(r) {
  const { applied } = applyAssist(addrDlg, r)
  if (applied) ElMessage.success('已填入建议值，核对后点「添加」')
}

const routeAiValues = computed(() => ({
  dst: routeDlg.dst, via: routeDlg.via, dev: routeDlg.dev, metric: routeDlg.metric,
}))
function applyRouteAssist(r) {
  const { applied } = applyAssist(routeDlg, r)
  if (applied) ElMessage.success('已填入建议值，核对后点「添加」')
}

const renameAiValues = computed(() => ({ ifname: renameDlg.ifname, name: renameDlg.name }))
function applyRenameAssist(r) {
  const { applied } = applyAssist(renameDlg, r)
  if (applied) ElMessage.success('已填入建议值，核对后点「改名」')
}

const coreAiValues = computed(() => ({
  pattern: coreDlg.pattern,
  usesPid: coreDlg.usesPid ? 'true' : 'false',
}))
const coreAiContext = computed(() => {
  const o = coreOut.value || {}
  return {
    current_pattern: o.pattern || '',
    uses_pid: o.uses_pid || '',
    systemd_coredump: !!o.systemd,
    files: (o.files || []).slice(0, 10).map((f) => f.name || f.path || ''),
  }
})
function applyCoreAssist(r) {
  const { applied } = applyAssist(coreDlg, r, { bools: ['usesPid'] })
  if (applied) ElMessage.success('已填入建议值，核对后点「保存」')
}

const rlimitAiValues = computed(() => ({ soft: rlimitDlg.soft, hard: rlimitDlg.hard }))
const rlimitAiContext = computed(() => ({
  pid: rlimitDlg.pid,
  comm: rlimitDlg.comm,
  item: rlimitDlg.item,
  limits: (limitsOut.value && limitsOut.value.rows) || [],
}))
function applyRlimitAssist(r) {
  const { applied } = applyAssist(rlimitDlg, r)
  if (applied) ElMessage.success('已填入建议值，核对后点「保存」')
}

const fwAiValues = computed(() => ({ chain: fwForm.chain, spec: fwForm.spec }))
const fwAiContext = computed(() => {
  const o = fwOut.value || {}
  return {
    backend: o.backend,
    editable: !!o.editable,
    root: !!o.root,
    chains: (o.chains || []).map((c) => ({ id: c.id, chain: c.chain, table: c.table, hint: c.hint })),
    rules: (o.rules || []).slice(0, 60).map((r) => ({ chain: r.chain, spec: r.spec })),
  }
})
function applyFwAssist(r) {
  const { applied } = applyAssist(fwForm, r)
  if (applied) ElMessage.success('已填入建议值，核对后点「添加」')
}

const diagAiValues = computed(() => ({
  cmd: diagForm.cmd,
  host: diagForm.host,
  ifname: diagForm.ifname,
  lines: String(diagForm.lines),
}))
const diagAiContext = computed(() => {
  const cfg = netCfg.value || {}
  return {
    commands: diagGroups.flatMap((g) => (g.items || []).map((i) => ({ id: i.id, label: i.label, group: g.label }))),
    interfaces: (cfg.interfaces || []).map((i) => ({ ifname: i.ifname, addresses: i.addresses, method: i.method })),
    neighbors: netAiNeighbors.value,
    default_routes: cfg.default_routes || [],
  }
})
function applyDiagAssist(r) {
  const { applied } = applyAssist(diagForm, r, { ints: ['lines'], clamp: { lines: [10, 2000] } })
  if (applied) ElMessage.success('已填入建议值，核对后点「执行」')
}

const straceAiValues = computed(() => ({
  pid: String(straceForm.pid || ''),
  seconds: String(straceForm.seconds),
  lines: String(straceForm.lines),
  filter: straceForm.filter,
}))
// 页面上没有进程列表，只能如实告诉模型「pid 由用户确认」
const straceAiContext = computed(() => ({ note: '页面没有进程列表，pid 需用户自己确认' }))
function applyStraceAssist(r) {
  const { applied } = applyAssist(straceForm, r, {
    ints: ['pid', 'seconds', 'lines'],
    clamp: { seconds: [1, 20], lines: [20, 800] },
  })
  if (applied) ElMessage.success('已填入建议值，核对后点「开始跟踪」')
}

const netRules = computed(() => ({
  cidr: netDlg.mode === 'static'
    ? [
        { required: true, message: '请填写地址/前缀', trigger: 'blur' },
        { pattern: /^[0-9a-fA-F:.]+\/\d{1,3}$/, message: '格式如 192.168.1.20/24', trigger: 'blur' },
      ]
    : [],
  gateway: netDlg.gateway
    ? [{ pattern: /^[0-9a-fA-F:.]+$/, message: '网关要写成 IP', trigger: 'blur' }]
    : [],
  dns: netDlg.dns
    ? [{ pattern: /^[0-9a-fA-F:.\s,]+$/, message: 'DNS 只填 IP，用空格分隔', trigger: 'blur' }]
    : [],
}))
const routeRules = {
  dst: [
    { required: true, message: '请填写目标', trigger: 'blur' },
    { pattern: /^(default|[0-9a-fA-F:.]+\/\d{1,3})$/, message: 'default 或 CIDR，如 10.0.0.0/8', trigger: 'blur' },
  ],
  via: [{ pattern: /^[0-9a-fA-F:.]*$/, message: '网关要写成 IP', trigger: 'blur' }],
  dev: [
    { required: true, message: '请填写出口接口', trigger: 'blur' },
    { pattern: /^[A-Za-z0-9._-]{1,15}$/, message: '接口名最长 15 个字符', trigger: 'blur' },
  ],
  metric: [{ pattern: /^\d{0,5}$/, message: 'metric 是数字', trigger: 'blur' }],
}

function stopPending() {
  if (applyTimer) clearInterval(applyTimer)
  applyTimer = null
  applyPending.active = false
}

function startPending(data) {
  const sec = Number(data && data.rollback_sec) || 0
  if (!sec) return
  applyPending.active = true
  applyPending.ifname = (data && data.ifname) || ''
  applyPending.left = sec
  if (applyTimer) clearInterval(applyTimer)
  applyTimer = setInterval(() => {
    applyPending.left -= 1
    if (applyPending.left <= 0) {
      stopPending()
      loadNetCfg()
    }
  }, 1000)
}

async function loadNetCfg() {
  netCfgLoading.value = true
  netCfg.value = await call('net_config', {}, netCfgErr)
  netCfgLoading.value = false
}

function openNetDlg(row) {
  netDlg.ifname = row.ifname
  netDlg.mode = row.method === 'dhcp' ? 'dhcp' : 'static'
  netDlg.cidr = (row.addresses || [])[0] || ''
  netDlg.gateway = row.gateway || ''
  netDlg.dns = (row.dns || []).join(' ')
  netDlg.rollback = 120
  netDlg.open = true
  loadAiNeighbors()
}

async function submitNet() {
  if (!netFormRef.value) return
  try { await netFormRef.value.validate() } catch (e) { return }
  noteAssistSubmit(netAiKey.value, netDlg)
  const op = netDlg.mode === 'dhcp' ? 'net_dhcp' : 'net_static'
  const params = { ifname: netDlg.ifname, rollback_sec: netDlg.rollback }
  if (netDlg.mode === 'static') {
    params.cidr = netDlg.cidr.trim()
    params.gateway = netDlg.gateway.trim()
    params.dns = netDlg.dns.split(/[,\s]+/).filter(Boolean)
  }
  netDlg.saving = true
  try {
    const d = await doOp(op, params, '配置已应用')
    netDlg.open = false
    startPending(d)
    loadNetCfg()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    netDlg.saving = false
  }
}

async function confirmNet() {
  try {
    await doOp('net_confirm', {}, '已保留当前配置')
    stopPending()
    loadNetCfg()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

async function rollbackNet() {
  try {
    await doOp('net_rollback', {}, '已回滚')
    stopPending()
    loadNetCfg()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

function openRouteDlg() {
  routeDlg.dst = 'default'
  routeDlg.via = ''
  routeDlg.dev = ''
  routeDlg.metric = ''
  routeDlg.open = true
}

async function submitRoute() {
  if (!routeFormRef.value) return
  try { await routeFormRef.value.validate() } catch (e) { return }
  noteAssistSubmit('sysop.network.route_add', routeDlg)
  const params = { dst: routeDlg.dst.trim(), dev: routeDlg.dev.trim() }
  if (routeDlg.via.trim()) params.via = routeDlg.via.trim()
  if (routeDlg.metric.trim()) params.metric = Number(routeDlg.metric.trim())
  routeDlg.saving = true
  try {
    await doOp('route_add', params, '路由已添加')
    routeDlg.open = false
    ipScope.value = 'route'
    loadIp()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    routeDlg.saving = false
  }
}

function delRoute(row) {
  const via = row.gateway || ''
  const what = row.dst === 'default' ? '默认路由' : row.dst
  confirmed(`确定删除${what}${via ? '（网关 ' + via + '）' : ''}？`, async () => {
    const params = { dst: row.dst || 'default', dev: row.dev }
    if (via) params.via = via
    if (row.metric) params.metric = row.metric
    await doOp('route_del', params, '路由已删除')
    loadIp()
  })
}

// ---------------------------------------------------------------- 名称/备注与控制

const apiBase = computed(() => '/api/v1/agents/' + encodeURIComponent(props.devid) + '/sysop')
const canMeta = computed(() => !props.isLocal && can('device.sysop.meta'))
const canControl = computed(() => can('device.sysop.write') && !!(info.value && info.value.root))

const metaItems = ref([])
const metaMap = computed(() => {
  const m = new Map()
  for (const it of metaItems.value) m.set(it.scope + '|' + it.key, it)
  return m
})
function metaOf(scope, key) {
  return metaMap.value.get(scope + '|' + String(key)) || null
}
function labelOf(scope, key) {
  const m = metaOf(scope, key)
  return m && m.name ? m.name : String(key || '—')
}
function noteOf(scope, key) {
  const m = metaOf(scope, key)
  return m && m.note ? m.note : ''
}

const editDlg = reactive({ open: false, scope: '', key: '', raw: '', name: '', note: '', saving: false })
const addrFormRef = ref(null)
const addrDlg = reactive({ open: false, ifname: '', cidr: '', saving: false })
const renameFormRef = ref(null)
const renameDlg = reactive({ open: false, ifname: '', name: '', saving: false })

const coreDlg = reactive({ open: false, pattern: '', usesPid: false, preset: '', saving: false })
const rlimitDlg = reactive({ open: false, pid: 0, comm: '', key: '', item: '', soft: '', hard: '', saving: false })
const fwForm = reactive({ chain: '', spec: '', saving: false })
const fwSpecExample = computed(() => (fwOut.value && fwOut.value.backend === 'nftables')
  ? 'tcp dport 8080 accept'
  : '-p tcp --dport 8080 -j ACCEPT')
const fwSpecHint = computed(() => (fwOut.value && fwOut.value.backend === 'nftables')
  ? 'nft 语法，例：tcp dport 8080 accept、ip saddr 192.0.2.0/24 drop；规则加在所选链末尾'
  : 'iptables 语法，例：-p tcp --dport 8080 -j ACCEPT；规则加在所选链末尾')

const addrRules = {
  ifname: [{ required: true, message: '请填写接口名', trigger: 'blur' }],
  cidr: [
    { required: true, message: '请填写地址/前缀', trigger: 'blur' },
    { pattern: /^[0-9a-fA-F:.]+\/\d{1,3}$/, message: '格式如 192.168.1.20/24', trigger: 'blur' },
  ],
}
const renameRules = {
  ifname: [{ required: true, message: '请填写原接口名', trigger: 'blur' }],
  name: [
    { required: true, message: '请填写新名称', trigger: 'blur' },
    { pattern: /^[A-Za-z0-9._-]{1,15}$/, message: '只能字母数字 . _ -，最长 15 个字符', trigger: 'blur' },
  ],
}

async function loadMeta() {
  if (props.isLocal) return
  try {
    const r = await Api.get(apiBase.value + '/meta')
    metaItems.value = (r && r.items) || []
  } catch (e) {
    // 元数据读不到不影响查询，编辑按钮会提示失败
    metaItems.value = []
  }
}

function openMeta(scope, key, raw) {
  const m = metaOf(scope, key)
  editDlg.open = true
  editDlg.scope = scope
  editDlg.key = String(key)
  editDlg.raw = raw || String(key)
  editDlg.name = (m && m.name) || ''
  editDlg.note = (m && m.note) || ''
}

async function saveMeta() {
  if (!canMeta.value) return
  editDlg.saving = true
  try {
    const r = await Api.put(apiBase.value + '/meta', {
      scope: editDlg.scope, key: editDlg.key, name: editDlg.name, note: editDlg.note,
    })
    const key = editDlg.scope + '|' + editDlg.key
    metaItems.value = metaItems.value.filter((it) => it.scope + '|' + it.key !== key)
    if (r && r.item) metaItems.value.push(r.item)
    ElMessage.success('已保存')
    editDlg.open = false
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    editDlg.saving = false
  }
}

async function doOp(op, params, okMsg) {
  const r = await Api.post(apiBase.value, { op, params: params || {} })
  if (!r || r.ok !== true) throw new Error((r && r.error) || '操作失败')
  ElMessage.success(okMsg || '已执行')
  return r.data || {}
}

async function confirmed(text, fn) {
  try {
    await ElMessageBox.confirm(text, '确认操作', {
      type: 'warning', confirmButtonText: '执行', cancelButtonText: '取消',
    })
  } catch (e) {
    return
  }
  try {
    await fn()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

function onLinkCmd(row, cmd) {
  if (cmd === 'up' || cmd === 'down') {
    const word = cmd === 'up' ? '启用' : '停用'
    confirmed(`确定${word}接口 ${row.ifname}？停用会中断该接口上的连接。`, async () => {
      await doOp('net_link', { ifname: row.ifname, action: cmd }, `${row.ifname} 已${word}`)
      loadIp()
    })
    return
  }
  if (cmd === 'rename') {
    renameDlg.ifname = row.ifname
    renameDlg.name = ''
    renameDlg.open = true
  }
}

function delAddr(row) {
  const cidr = row.address + '/' + row.prefixlen
  confirmed(`确定删除接口 ${row.ifname} 上的地址 ${cidr}？`, async () => {
    await doOp('net_addr_del', { ifname: row.ifname, cidr }, '地址已删除')
    loadIp()
  })
}

function openAddrDlg() {
  addrDlg.ifname = ''
  addrDlg.cidr = ''
  addrDlg.open = true
}

async function submitAddr() {
  if (!addrFormRef.value) return
  try { await addrFormRef.value.validate() } catch (e) { return }
  noteAssistSubmit('sysop.addr.add_addr', addrDlg)
  addrDlg.saving = true
  try {
    await doOp('net_addr_add', { ifname: addrDlg.ifname, cidr: addrDlg.cidr }, '地址已添加')
    addrDlg.open = false
    loadIp()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    addrDlg.saving = false
  }
}

function openRenameDlg() {
  renameDlg.ifname = ''
  renameDlg.name = ''
  renameDlg.open = true
}

async function submitRename() {
  if (!renameFormRef.value) return
  try { await renameFormRef.value.validate() } catch (e) { return }
  noteAssistSubmit('sysop.network.iface_rename', renameDlg)
  renameDlg.saving = true
  try {
    await doOp('net_rename', { ifname: renameDlg.ifname, name: renameDlg.name }, '接口已改名')
    renameDlg.open = false
    loadIp()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    renameDlg.saving = false
  }
}

const wifiIface = computed(() => {
  const list = (wifiOut.value && wifiOut.value.interfaces) || []
  const want = wifiForm.iface || (wifiOut.value && wifiOut.value.iface) || ''
  return list.find((i) => i.name === want) || list[0] || null
})
const wifiLinkTag = computed(() => {
  const i = wifiIface.value
  if (!i) return { type: 'info', text: '无接口' }
  const up = i.state === 'up' || i.wpa_state === 'COMPLETED'
  return up ? { type: 'success', text: '已连接' }
            : { type: 'info', text: i.wpa_state || i.state || '未连接' }
})
const wifiSignalText = computed(() => {
  const s = wifiIface.value && wifiIface.value.signal
  if (s === '' || s === undefined || s === null) return '—'
  return s + ' dBm'
})
const wifiScanRows = computed(() => (wifiOut.value && wifiOut.value.scan) || [])

const modemTone = computed(() => {
  const list = (modemOut.value && modemOut.value.modems) || []
  if (!list.length) return 'info'
  return list.some((m) => m.state === 'connected') ? 'success' : 'warning'
})
const modemStateText = computed(() => {
  const list = (modemOut.value && modemOut.value.modems) || []
  if (!list.length) return '未检测到模块'
  return list.some((m) => m.state === 'connected') ? '已连接' : '未连接'
})

const bleAdapters = computed(() => (bleOut.value && bleOut.value.adapters) || [])
const bleDevices = computed(() => (bleOut.value && bleOut.value.devices) || [])
const bleCurrent = computed(() =>
  bleAdapters.value.find((a) => a.hci === bleForm.hci) || bleAdapters.value[0] || null)

// 概览用：每类外设是否检测到，点击直接切到对应分组
const periChips = computed(() => {
  const usb = ((usbOut.value && usbOut.value.rows) || []).length
  const gpio = ((gpioOut.value && gpioOut.value.chips) || []).length
  const wifi = ((wifiOut.value && wifiOut.value.interfaces) || []).length
  const modem = ((modemOut.value && modemOut.value.modems) || []).length
  const ble = bleAdapters.value.length
  const i2c = ((i2cOut.value && i2cOut.value.buses) || []).length
  const spi = ((spiOut.value && spiOut.value.devices) || []).length
  const serial = serialRows.value.length
  return [
    { key: 'serial', label: '串口', text: serial ? serial + ' 个' : '未检测到', on: serial > 0 },
    { key: 'gpio', label: 'GPIO', text: gpio ? gpio + ' 个芯片' : '未检测到', on: gpio > 0 },
    { key: 'usb', label: 'USB', text: usb ? usb + ' 个设备' : '未检测到', on: usb > 0 },
    { key: 'modem', label: '4G', text: modem ? modem + ' 个模块' : '未检测到', on: modem > 0 },
    { key: 'wifi', label: 'Wi-Fi', text: wifi ? wifi + ' 个网卡' : '未检测到', on: wifi > 0 },
    { key: 'ble', label: '蓝牙', text: ble ? ble + ' 个适配器' : '未检测到', on: ble > 0 },
    { key: 'i2c', label: 'I2C', text: i2c ? i2c + ' 条总线' : '未检测到', on: i2c > 0 },
    { key: 'spi', label: 'SPI', text: spi ? spi + ' 个节点' : '未检测到', on: spi > 0 },
  ]
})
const periSummary = computed(() => {
  const list = periChips.value
  return '已检测 ' + list.filter((p) => p.on).length + ' 类 / 共 ' + list.length + ' 类'
})
const periLoading = computed(() =>
  usbLoading.value || gpioLoading.value || wifiLoading.value || modemLoading.value ||
  bleLoading.value || i2cLoading.value || spiLoading.value)

async function call(op, params, errRef) {
  errRef.value = ''
  try {
    const r = await Api.post('/api/v1/agents/' + encodeURIComponent(props.devid) + '/sysop', { op, params: params || {} })
    if (!r || r.ok !== true) {
      errRef.value = (r && r.error) || '查询失败'
      return null
    }
    return r.data || {}
  } catch (e) {
    errRef.value = e.message || String(e)
    return null
  }
}

function copy(text) {
  if (text) copyText(text)
}

async function loadInfo() {
  infoLoading.value = true
  info.value = await call('info', {}, infoErr)
  infoLoading.value = false
}

async function runStrace() {
  noteAssistSubmit('sysop.diag.strace', straceForm)
  straceLoading.value = true
  straceOut.value = await call('strace', {
    pid: straceForm.pid,
    seconds: straceForm.seconds,
    lines: straceForm.lines,
    filter: straceForm.filter,
  }, straceErr)
  straceLoading.value = false
}

async function loadCore() {
  coreLoading.value = true
  coreOut.value = await call('coredump', {}, coreErr)
  coreLoading.value = false
}

async function loadLimits() {
  limitsLoading.value = true
  limitsOut.value = await call('limits', { pid: limitsForm.pid }, limitsErr)
  limitsLoading.value = false
}

async function loadFw() {
  fwLoading.value = true
  const data = await call('firewall', {}, fwErr)
  fwOut.value = data
  fwLoading.value = false
  if (!data || !data.editable) return
  const chains = data.chains || []
  if (chains.some((c) => c.id === fwForm.chain)) return
  const preferred = chains.find((c) => /^(input|forward)$/i.test(c.chain)) || chains[0]
  fwForm.chain = preferred ? preferred.id : ''
}

// ---------------------------------------------------------------- 控制（rlimit / core / 账号 / 防火墙）

function openCoreDlg() {
  coreDlg.open = true
  coreDlg.pattern = coreOut.value.pattern || ''
  coreDlg.usesPid = String(coreOut.value.uses_pid) === '1'
  coreDlg.preset = ''
}

function applyCorePreset(v) {
  if (v) coreDlg.pattern = v
}

async function saveCore() {
  if (!coreDlg.pattern.trim()) {
    ElMessage.warning('请填写 core_pattern')
    return
  }
  noteAssistSubmit('sysop.core.core_pattern', coreDlg)
  coreDlg.saving = true
  try {
    const d = await doOp('core_set', {
      pattern: coreDlg.pattern.trim(),
      uses_pid: coreDlg.usesPid ? 1 : 0,
    }, '已保存')
    if (coreOut.value) {
      coreOut.value.pattern = d.pattern
      coreOut.value.uses_pid = d.uses_pid
    }
    coreDlg.open = false
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    coreDlg.saving = false
  }
}

function openRlimitDlg(row) {
  rlimitDlg.open = true
  rlimitDlg.pid = limitsOut.value.pid
  rlimitDlg.comm = limitsOut.value.comm
  rlimitDlg.key = row.key
  rlimitDlg.item = row.item
  rlimitDlg.soft = row.soft
  rlimitDlg.hard = row.hard
}

async function saveRlimit() {
  noteAssistSubmit('sysop.rlimit.rlimit_set', rlimitDlg)
  rlimitDlg.saving = true
  try {
    await doOp('rlimit_set', {
      pid: rlimitDlg.pid,
      key: rlimitDlg.key,
      soft: rlimitDlg.soft,
      hard: rlimitDlg.hard,
    }, '已调整')
    rlimitDlg.open = false
    await loadLimits()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    rlimitDlg.saving = false
  }
}

async function toggleUserLock(row) {
  const word = row.locked ? '解锁' : '锁定'
  confirmed(`${word}账号 ${row.name}？锁定后该账号将无法登录。`, async () => {
    const d = await doOp('user_lock', { name: row.name, action: row.locked ? 'unlock' : 'lock' }, `已${word}`)
    row.locked = d.locked
  })
}

function addFwRule() {
  if (!fwForm.chain) {
    ElMessage.warning('请选择链')
    return
  }
  if (!fwForm.spec.trim()) {
    ElMessage.warning('请填写规则表达式')
    return
  }
  confirmed(`在 ${fwChainName(fwForm.chain)} 末尾添加规则：${fwForm.spec.trim()}？`, async () => {
    noteAssistSubmit('sysop.fw.fw_add', fwForm)
    fwForm.saving = true
    try {
      await doOp('fw_add', { chain: fwForm.chain, spec: fwForm.spec.trim() }, '已添加')
      fwForm.spec = ''
      await loadFw()
    } finally {
      fwForm.saving = false
    }
  })
}

function delFwRule(row) {
  confirmed(`删除规则「${row.spec}」？删除后立即生效。`, async () => {
    await doOp('fw_del', { id: row.id }, '已删除')
    await loadFw()
  })
}

function fwChainName(id) {
  const c = (fwOut.value && fwOut.value.chains || []).find((x) => x.id === id)
  return c ? (c.table + '/' + c.chain) : id
}

async function loadIp() {
  ipLoading.value = true
  ipOut.value = await call('ip', { scope: ipScope.value }, ipErr)
  ipLoading.value = false
}

async function runPing() {
  if (!pingForm.host) {
    ElMessage.warning('请填写目标地址')
    return
  }
  pingLoading.value = true
  pingOut.value = await call('ping', { host: pingForm.host, count: pingForm.count }, pingErr)
  pingLoading.value = false
}

async function loadUsers() {
  usersLoading.value = true
  usersOut.value = await call('users', {}, usersErr)
  usersLoading.value = false
}

async function loadUsb() {
  usbLoading.value = true
  usbOut.value = await call('usb', {}, usbErr)
  usbLoading.value = false
}

async function loadI2c() {
  i2cLoading.value = true
  i2cErr.value = ''
  i2cOut.value = await call('i2c', {}, i2cErr)
  i2cLoading.value = false
}

async function scanI2c(bus) {
  i2cScanning.value = bus
  i2cErr.value = ''
  const d = await call('i2c', { bus }, i2cErr)
  i2cScanning.value = -1
  if (d) i2cScan[bus] = d.addresses || []
}

async function loadSpi() {
  spiLoading.value = true
  spiErr.value = ''
  spiOut.value = await call('spi', {}, spiErr)
  spiLoading.value = false
}

async function loadGpio() {
  gpioLoading.value = true
  gpioErr.value = ''
  try {
    const r = await Api.post(apiBase.value, { op: 'gpio', params: {} })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取失败')
    gpioOut.value = r.data || {}
    expandedChips.value.forEach((name) => loadChipLines(name, true))
  } catch (e) {
    gpioErr.value = e.message || String(e)
    gpioOut.value = null
  } finally {
    gpioLoading.value = false
  }
}

// ---------------------------------------------------------------- GPIO 引脚

function chipLines(name) {
  if (!lineData[name]) lineData[name] = { loading: false, err: '', rows: [] }
  return lineData[name]
}

function chipAlias(name) {
  const m = metaOf('gpio', name)
  return (m && m.name) || ''
}

function lineLabel(l) {
  const m = metaOf('gpio', String(l.num))
  return (m && m.name) || l.name || '未命名'
}

function resetDraft(l) {
  drafts[l.num] = {
    direction: l.direction === 'out' ? 'out' : 'in',
    valueBool: l.value === 1,
    activeLow: !!l.active_low,
    drive: l.drive || 'push-pull',
  }
}

function lineDraft(l) {
  if (!drafts[l.num]) resetDraft(l)
  return drafts[l.num]
}

// 被别的程序占用（不是本 agent 申请的）时不允许改
function busyOther(l) {
  return !!l.busy && !l.ours
}

async function loadChipLines(name, force) {
  const st = chipLines(name)
  if (st.loading) return
  if (!force && st.rows.length) return
  st.loading = true
  st.err = ''
  try {
    const r = await Api.post(apiBase.value, { op: 'gpio', params: { chip: name } })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取失败')
    st.rows = (r.data && r.data.lines) || []
    st.rows.forEach(resetDraft)
  } catch (e) {
    st.err = e.message || String(e)
    st.rows = []
  } finally {
    st.loading = false
  }
}

function onChipDblClick(row) {
  if (chipTableRef.value) chipTableRef.value.toggleRowExpansion(row)
}

function onChipExpand(row, arg) {
  const open = Array.isArray(arg) ? arg.some((r) => r.name === row.name) : !!arg
  const i = expandedChips.value.indexOf(row.name)
  if (open && i < 0) expandedChips.value.push(row.name)
  if (!open && i >= 0) expandedChips.value.splice(i, 1)
  if (open) loadChipLines(row.name)
}

async function applyLine(l, chip) {
  const d = lineDraft(l)
  const run = async () => {
    savingNum.value = l.num
    try {
      await doOp('gpio_apply', {
        num: l.num,
        direction: d.direction,
        value: d.valueBool ? 1 : 0,
        active_low: d.activeLow ? 1 : 0,
        drive: d.drive,
      }, l.ours ? '已应用' : '已申请')
      await loadChipLines(chip, true)
    } catch (e) {
      ElMessage.error(e.message || String(e))
    } finally {
      savingNum.value = 0
    }
  }
  // 首次把引脚设成输出会立刻驱动电平，先确认一次
  if (!l.ours && d.direction === 'out') {
    confirmed(`引脚 ${l.num} 将由本机输出${d.valueBool ? '高' : '低'}电平，确认？`, run)
    return
  }
  run()
}

async function readLine(l) {
  try {
    const r = await Api.post(apiBase.value, { op: 'gpio_read', params: { num: l.num } })
    if (!r || r.ok !== true) throw new Error((r && r.error) || '读取失败')
    l.value = (r.data || {}).value
    ElMessage.success(`引脚 ${l.num}：${l.value ? '高' : '低'}电平`)
  } catch (e) {
    ElMessage.error(e.message || String(e))
  }
}

function releaseLine(l, chip) {
  confirmed(`释放引脚 ${l.num}？依赖它的程序会立即失去控制。`, async () => {
    try {
      await doOp('gpio_release', { num: l.num }, '已释放')
      await loadChipLines(chip, true)
    } catch (e) {
      ElMessage.error(e.message || String(e))
    }
  })
}

function onLineCmd(l, chip, cmd) {
  if (cmd === 'read') readLine(l)
  if (cmd === 'release') releaseLine(l, chip)
}

function freqBand(freq) {
  const f = Number(freq) || 0
  if (f >= 5925) return '6 GHz'
  if (f >= 4900) return '5 GHz'
  if (f >= 2400) return '2.4 GHz'
  return f ? f + ' MHz' : '—'
}

function wifiSecurity(flags) {
  const s = String(flags || '')
  if (s.includes('WPA3')) return 'WPA3'
  if (s.includes('WPA2')) return 'WPA2'
  if (s.includes('WPA')) return 'WPA'
  if (s.includes('WEP')) return 'WEP'
  return s.includes('ESS') ? '开放' : '—'
}

function modemStateLabel(s) {
  const map = {
    connected: '已连接', registered: '已注册', searching: '搜网中', enabled: '已启用',
    disabled: '已禁用', locked: '已锁定', initializing: '初始化', failed: '失败',
  }
  return map[s] || s || '—'
}

async function loadWifi() {
  wifiLoading.value = true
  const d = await call('wifi', { iface: wifiForm.iface }, wifiErr)
  wifiLoading.value = false
  if (!d) return
  wifiOut.value = d
  if (!wifiForm.iface && d.iface) wifiForm.iface = d.iface
}

async function scanWifi() {
  wifiScanning.value = true
  const d = await call('wifi', { action: 'scan', iface: wifiForm.iface }, wifiErr)
  wifiScanning.value = false
  if (!d) return
  wifiOut.value = d
  if (!wifiForm.iface && d.iface) wifiForm.iface = d.iface
  if (!(d.scan || []).length && !d.text) ElMessage.info('这次没有扫到网络，稍后再试')
}

function pickSsid(row) {
  wifiForm.ssid = row.ssid || ''
  if (!row.ssid) ElMessage.info('隐藏网络需要手填 SSID')
}

async function connectWifi() {
  try { await wifiFormRef.value.validate() } catch (e) { return }
  wifiSaving.value = true
  try {
    await doOp('wifi_set', {
      action: 'connect',
      iface: wifiForm.iface,
      ssid: wifiForm.ssid.trim(),
      psk: wifiForm.psk,
    }, '已发起连接')
    wifiForm.psk = ''
    await loadWifi()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    wifiSaving.value = false
  }
}

function disconnectWifi() {
  confirmed('断开当前 Wi-Fi？设备上的配置会保留，之后可以重新连接。', async () => {
    await doOp('wifi_set', { action: 'disconnect', iface: wifiForm.iface }, '已断开')
    await loadWifi()
  })
}

async function loadModem() {
  modemLoading.value = true
  const d = await call('modem', {}, modemErr)
  modemLoading.value = false
  if (!d) return
  modemOut.value = d
  const p = d.profile || {}
  if (!modemForm.apn) modemForm.apn = p.apn || ''
  if (!modemForm.username) modemForm.username = p.username || ''
}

async function saveModem() {
  try { await modemFormRef.value.validate() } catch (e) { return }
  modemSaving.value = true
  try {
    const body = { action: 'save', apn: modemForm.apn.trim(), username: modemForm.username.trim() }
    if (modemForm.password) body.password = modemForm.password
    await doOp('modem_set', body, 'APN 配置已保存')
    modemForm.password = ''
    await loadModem()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    modemSaving.value = false
  }
}

async function connectModem() {
  try { await modemFormRef.value.validate() } catch (e) { return }
  modemConnecting.value = true
  try {
    const body = { action: 'connect', apn: modemForm.apn.trim(), username: modemForm.username.trim() }
    if (modemForm.password) body.password = modemForm.password
    const list = (modemOut.value && modemOut.value.modems) || []
    if (list.length) body.modem = list[0].index
    await doOp('modem_set', body, '已发起拨号')
    modemForm.password = ''
    await loadModem()
  } catch (e) {
    ElMessage.error(e.message || String(e))
  } finally {
    modemConnecting.value = false
  }
}

function disconnectModem() {
  confirmed('断开 4G 连接？已保存的 APN 不会删除。', async () => {
    const list = (modemOut.value && modemOut.value.modems) || []
    const body = { action: 'disconnect' }
    if (list.length) body.modem = list[0].index
    await doOp('modem_set', body, '已断开')
    await loadModem()
  })
}

async function loadBle() {
  bleLoading.value = true
  const d = await call('ble', {}, bleErr)
  bleLoading.value = false
  if (!d) return
  bleOut.value = d
  const list = d.adapters || []
  if (!bleForm.hci && list.length) bleForm.hci = list[0].hci
  blePower.value = !!(bleCurrent.value && bleCurrent.value.powered)
}

async function scanBle() {
  bleScanning.value = true
  const d = await call('ble', { action: 'scan', hci: bleForm.hci }, bleErr)
  bleScanning.value = false
  if (!d) return
  bleOut.value = { ...(bleOut.value || {}), ...d }
  if (!(d.devices || []).length) ElMessage.info('6 秒内没有扫到周边设备')
}

async function toggleBle(on) {
  try {
    await doOp('ble_set', { action: on ? 'on' : 'off', hci: bleForm.hci }, on ? '蓝牙已开启' : '蓝牙已关闭')
    await loadBle()
  } catch (e) {
    blePower.value = !on
    ElMessage.error(e.message || String(e))
  }
}

async function loadPeripherals() {
  await Promise.all([loadUsb(), loadGpio(), loadWifi(), loadModem(), loadBle(), loadI2c(), loadSpi()])
}

// 每个分类第一次进入时才发请求，避免一打开就同时跑多条命令
function ensureCat(name) {
  if (loaded[name]) return
  loaded[name] = true
  if (name === 'sysdiag') loadSysinfo()
  else if (name === 'limits') loadLimits()
  else if (name === 'fw') loadFw()
  else if (name === 'net') {
    loadIp()
    loadNetCfg()
  }
  else if (name === 'users') loadUsers()
  else if (name === 'dev') loadPeripherals()
}

onUnmounted(() => {
  if (applyTimer) clearInterval(applyTimer)
})

onMounted(() => {
  loadInfo()
  loadMeta()
  loaded.diag = true
  loadCore()
})
</script>

<style scoped>
.sysop-head {
  display: flex;
  align-items: center;
  gap: 8px;
  margin-bottom: 10px;
  flex-wrap: wrap;
}
.sysop-title {
  display: flex;
  align-items: center;
  gap: 8px;
  font-weight: 600;
}
.sysop-card {
  border: 1px solid var(--el-border-color-lighter);
  border-radius: 6px;
  padding: 12px;
  margin-bottom: 14px;
}
.sysop-card-h {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  margin-bottom: 10px;
}
.sysop-card-t {
  font-weight: 600;
}
.sysop-form {
  display: flex;
  align-items: center;
  flex-wrap: wrap;
  gap: 10px;
  margin-bottom: 8px;
}
/* 进程诊断的四个字段 + 动作：定宽栅格，避免 inline 表单在窄容器里标签与控件错行 */
.strace-form {
  display: grid;
  grid-template-columns: 150px 170px 150px minmax(220px, 1fr) auto;
  align-items: end;
  gap: 10px 12px;
}
.strace-form :deep(.el-form-item) {
  margin-bottom: 0;
  display: flex;
  flex-direction: column;
  align-items: flex-start;
}
.strace-form :deep(.el-form-item__label) {
  width: auto !important;
  padding: 0 0 4px;
  line-height: 18px;
  font-size: 12px;
}
.strace-form :deep(.el-form-item__content) {
  margin-left: 0 !important;
  width: 100%;
}
.strace-num {
  display: flex;
  align-items: center;
  gap: 6px;
}
.strace-num :deep(.el-input-number) {
  width: 100%;
}
.strace-filter :deep(.el-input) {
  width: 100%;
}
.strace-acts :deep(.el-form-item__content) {
  display: flex;
  align-items: center;
  gap: 6px;
}
.sysop-form :deep(.el-form-item) {
  margin-bottom: 0;
}
.sysop-meta {
  display: flex;
  align-items: center;
  gap: 8px;
  flex-wrap: wrap;
  margin: 8px 0;
  font-size: 12px;
}
.sysop-table {
  margin-top: 8px;
}
.i2c-addrs {
  display: flex;
  flex-wrap: wrap;
  gap: 4px;
}
:deep(.el-empty.sysop-empty) {
  padding: 10px 0;
}
.sysop-hint {
  margin-top: 8px;
  font-size: 12px;
  color: var(--el-text-color-secondary);
}
.sysop-alias {
  display: flex;
  align-items: center;
  gap: 4px;
}
.sysop-edit {
  opacity: .55;
}
.sysop-alias:hover .sysop-edit {
  opacity: 1;
}
.sysop-note {
  margin-top: 2px;
  font-size: 12px;
  color: var(--el-text-color-secondary);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}
.dlg-form {
  margin-top: 12px;
}
.sysop-sec {
  margin-top: 12px;
}
.sysop-sec-h {
  display: flex;
  align-items: center;
  gap: 8px;
  margin-bottom: 4px;
  font-size: 12px;
}
.sysop-pre {
  margin: 0;
  max-height: 360px;
  overflow: auto;
  padding: 10px;
  border-radius: 4px;
  background: var(--el-fill-color-light);
  font-family: var(--el-font-family-mono, monospace);
  font-size: 12px;
  line-height: 1.5;
  white-space: pre;
}
.unit {
  margin-left: 6px;
  color: var(--el-text-color-secondary);
  font-size: 12px;
}
.ai-fill-tag {
  margin-left: 8px;
  border-color: #d9dffb;
  color: #5b4bdd;
  background: linear-gradient(135deg, #f3f6ff, #fbf2ff);
}
.ai-inline {
  margin-left: 8px;
}
.w-pid {
  width: 130px;
}
.w-filter {
  width: 220px;
}
.w-host {
  width: 200px;
}
.w-diag {
  width: 260px;
}
.apply-btn {
  margin-left: 8px;
}
.apply-alert :deep(.el-alert__title) {
  display: flex;
  align-items: center;
  flex-wrap: wrap;
  gap: 6px;
}
.w-iface {
  width: 140px;
}
.gpio-chips :deep(.el-table__expanded-cell) {
  padding: 0;
  background: var(--el-fill-color-lighter);
}
.gpio-lines {
  padding: 6px 10px 10px 42px;
}
.gpio-line-table {
  margin-top: 0;
}
.gpio-off {
  margin-left: 4px;
  font-size: 12px;
}
.w-chain {
  width: 200px;
}
.w-spec {
  width: 320px;
}
.fw-hint {
  margin: -4px 0 10px;
  font-size: 12px;
}
.fw-spec {
  white-space: pre-wrap;
  word-break: break-all;
}
.fw-raw {
  margin-top: 12px;
  border-top: 1px solid var(--el-border-color-lighter);
}
@media (max-width: 640px) {
  .gpio-lines {
    padding: 4px 4px 8px 4px;
  }
  .w-filter,
  .w-host,
  .w-diag,
  .w-chain,
  .w-spec {
    width: 100%;
  }
  .sysop-form {
    display: block;
  }
  .sysop-form :deep(.el-form-item) {
    margin-bottom: 10px;
  }
}
/* ---- 外设：硬件概览 + 分组 ---- */
.peri-overview {
  background: var(--el-fill-color-lighter);
}
.peri-chips {
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
}
.peri-chip {
  margin: 0;
  border: 1px solid var(--el-border-color-lighter);
  background: var(--el-bg-color);
}
.peri-chip .peri-dot {
  display: inline-block;
  width: 6px;
  height: 6px;
  margin-right: 6px;
  border-radius: 50%;
  background: var(--el-color-info-light-3);
  vertical-align: 1px;
}
.peri-chip .peri-dot.on {
  background: var(--el-color-success);
}
.peri-chip .peri-name {
  font-weight: 600;
  margin-right: 6px;
}
.peri-chip .peri-state {
  margin-left: 2px;
  font-size: 12px;
  color: var(--el-text-color-secondary);
}
.peri-note {
  margin-top: 8px;
  line-height: 1.5;
}
.peri-tabs {
  margin-top: 6px;
}
.peri-sub {
  margin-top: 12px;
}
.peri-sub-t {
  margin-bottom: 4px;
  font-size: 12px;
  color: var(--el-text-color-secondary);
}
.peri-form {
  max-width: 460px;
  margin-top: 14px;
  padding-top: 10px;
  border-top: 1px dashed var(--el-border-color-lighter);
}
.peri-form .el-form-item {
  margin-bottom: 10px;
}
.peri-form-t {
  margin-bottom: 8px;
  font-size: 13px;
  font-weight: 600;
}

@media (max-width: 760px) {
  .peri-form {
    max-width: 100%;
  }
  .peri-chip .peri-state {
    display: none;
  }
}
</style>

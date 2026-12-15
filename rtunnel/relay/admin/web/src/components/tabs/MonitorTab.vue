<template>
<div class="panel feat-panel obs-panel">
    <el-segmented v-if="view === 'monitor'" v-model="monitorView" class="monitor-switch" size="small"
                  :options="MONITOR_VIEWS" @change="setMonitorView" />
    <el-tabs v-model="tab" class="feat-tabs hide-nav" @tab-change="onObsTab">
      <el-tab-pane label="采样曲线" name="series">
        <div class="tab-bar">
          <el-switch v-model="sampleAuto" active-text="自动采集" @change="onSampleAuto" />
          <span class="spacer" />
          <el-button size="small" @click="selectAllSeries">全选</el-button>
          <el-button size="small" @click="clearSeries">清空</el-button>
          <el-button size="small" @click="pullSeries(true)">全量</el-button>
        </div>
        <div class="series-bar">
          <span class="series-label">指标</span>
          <el-select ref="seriesSelectRef" v-model="selected" multiple filterable
                     placeholder="选择指标" class="series-select" @change="onSeriesPick">
            <template #header>
              <div class="series-pop-head">已选 {{ selected.length }} / {{ enabledCfg.length }}</div>
            </template>
            <el-option v-for="c in enabledCfg" :key="c.series" :label="seriesLabel(c.series)" :value="c.series" />
            <template #footer>
              <div class="series-pop-actions">
                <el-button v-if="canMetricEdit" size="small" text @click.stop="openProcPick">添加进程…</el-button>
                <el-button size="small" text @click.stop="selectAllSeries">全选</el-button>
                <el-button size="small" text @click.stop="clearSeries">清空</el-button>
              </div>
            </template>
          </el-select>
        </div>
        <div v-if="enabledCfg.length && canMetricEdit" class="series-tip">
          取消进程指标会停止该进程采样并释放缓存；系统指标只隐藏曲线。恢复采样到「采样配置」打开开关
        </div>
        <div v-else-if="enabledCfg.length" class="series-tip">
          本地页只读：取消 chip 只隐藏曲线，采样配置请在管理台修改
        </div>
        <div v-if="!isLocal" class="chart-box hist-box">
          <div class="chart-title">
            relay 分钟采样 · 近 6 小时
            <span class="spacer" />
            <span v-if="histErr" class="muted">{{ histErr }}</span>
            <span v-else-if="histPoints.length" class="muted">{{ histPoints.length }} 点</span>
            <el-button size="small" text @click="pullHistory">刷新</el-button>
          </div>
          <svg viewBox="0 0 600 120" preserveAspectRatio="none" role="img"
               aria-label="近 6 小时 CPU 与内存">
            <line x1="0" y1="110" x2="600" y2="110" class="ov-axis" />
            <polyline v-if="histMemPath" :points="histMemPath" class="ov-line mem" />
            <polyline v-if="histCpuPath" :points="histCpuPath" class="ov-line cpu" />
          </svg>
          <div v-if="!histPoints.length" class="muted chart-empty">
            还没有分钟级采样（打开此页后开始采样，约 1 分钟出第一个点；每分钟一次，保留 7 天）
          </div>
          <div v-else class="muted hist-sum">
            CPU 峰值 {{ histPeak.cpu }}% · 内存峰值 {{ histPeak.memPct }}%
            <span class="spacer" />
            <span class="ov-legend"><i class="dot cpu" />CPU</span>
            <span class="ov-legend"><i class="dot mem" />内存</span>
          </div>
        </div>
        <div v-if="!enabledCfg.length" class="muted">该设备还没有启用的采样指标，可在「采样配置」中添加</div>
        <template v-else>
          <div v-show="hasUnit('percent')" class="chart-box">
            <div class="chart-title">百分比</div>
            <canvas ref="percentEl" />
          </div>
          <div v-show="hasUnit('proc-cpu')" class="chart-box">
            <div class="chart-title">进程 CPU (%)</div>
            <div v-if="!unitHasPoints('proc-cpu')" class="chart-empty">等待第一个采样点…</div>
            <canvas ref="procCpuEl" />
          </div>
          <div v-show="hasUnit('proc-mem')" class="chart-box">
            <div class="chart-title">进程内存 (%)</div>
            <div v-if="!unitHasPoints('proc-mem')" class="chart-empty">等待第一个采样点…</div>
            <canvas ref="procMemEl" />
          </div>
          <div v-show="hasUnit('load')" class="chart-box">
            <div class="chart-title">负载</div>
            <canvas ref="loadEl" />
          </div>
          <div v-show="hasUnit('rate')" class="chart-box">
            <div class="chart-title">速率</div>
            <canvas ref="rateEl" />
          </div>
          <div v-show="hasUnit('temp')" class="chart-box">
            <div class="chart-title">温度 (°C)</div>
            <canvas ref="tempEl" />
          </div>
        </template>
      </el-tab-pane>
      <el-tab-pane label="采样配置" name="metric" lazy>
        <div class="tab-bar">
          <span class="muted">{{ seriesCfg.length }} 项 · {{ unsyncedCount }} 项未同步</span>
          <span v-if="!canMetricEdit" class="muted">· 本地页只读，采样配置请在管理台修改</span>
          <span class="spacer" />
          <el-button v-if="canMetricEdit" size="small" @click="openAddMetric">+ 添加指标</el-button>
        </div>
        <el-table ref="metricTable" class="row-edit-table" :data="metricPageRows" size="small" row-key="series" :show-header="!isPhone" @row-click="onMetricRow">
          <el-table-column type="expand">
            <template #default="{ row }">
              <div class="metric-edit" @click.stop>
                <div class="vform metric-form">
                  <div class="vform-row">
                    <span class="vlabel">采样间隔</span>
                    <div class="vcontrol">
                      <el-input-number v-model="row.interval_sec" :min="1" :max="300" :disabled="!canMetricEdit" size="small" />
                      <span class="vunit">秒</span>
                    </div>
                  </div>
                  <div class="vform-row">
                    <span class="vlabel">保留点数</span>
                    <div class="vcontrol">
                      <el-input-number v-model="row.points" :min="60" :max="86400" :disabled="!canMetricEdit" size="small" />
                      <span class="vunit">点</span>
                    </div>
                  </div>
                  <div class="vform-row">
                    <span class="vlabel">预计保留</span>
                    <div class="vcontrol"><span class="vreadonly num">{{ dur(row) }}</span></div>
                  </div>
                  <div class="vform-row">
                    <span class="vlabel">同步状态</span>
                    <div class="vcontrol"><span class="muted">{{ metricHint(row) }}</span></div>
                  </div>
                  <div class="vform-actions">
                    <span class="spacer" />
                    <el-button v-if="canMetricEdit" size="small" type="danger" plain @click="deleteMetric(row)">删除</el-button>
                    <el-button size="small" @click="cancelMetric">取消</el-button>
                    <el-button v-if="canMetricEdit" size="small" type="primary" @click="saveMetricRow(row)">保存并下发</el-button>
                  </div>
                </div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="isPhone" min-width="0">
            <template #default="{ row }">
              <div class="metric-card">
                <div class="metric-card-top">
                  <b>{{ seriesLabel(row.series) }}</b><span class="sub">{{ unitLabel(row.series) }}</span>
                  <span class="grow" />
                  <el-switch :model-value="row.enabled" :disabled="!canMetricEdit" @click.stop @change="(v) => toggleMetric(row, v)" />
                </div>
                <div class="metric-card-meta metric-card-sub">
                  <span class="num">{{ row.interval_sec }} s · {{ row.points }} 点 · {{ dur(row) }}</span>
                  <span class="grow" />
                  <span class="sync" :class="row.enabled ? (row.synced ? 'ok' : 'warn') : 'off'">
                    {{ row.enabled ? (row.synced ? '已同步' : '未同步') : '禁用' }}
                  </span>
                </div>
              </div>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="指标" min-width="150">
            <template #default="{ row }">
              <b>{{ seriesLabel(row.series) }}</b><span class="sub">{{ unitLabel(row.series) }}</span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="间隔" width="90">
            <template #default="{ row }"><span class="num">{{ row.interval_sec }} s</span></template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="保留" min-width="130">
            <template #default="{ row }">
              <span class="num">{{ row.points }} 点</span><span class="sub">· {{ dur(row) }}</span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="同步" width="110">
            <template #default="{ row }">
              <span class="sync" :class="row.enabled ? (row.synced ? 'ok' : 'warn') : 'off'">
                {{ row.enabled ? (row.synced ? '已同步' : '未同步') : '禁用' }}
              </span>
            </template>
          </el-table-column>
          <el-table-column v-if="!isPhone" label="启用" width="80">
            <template #default="{ row }">
              <el-switch :model-value="row.enabled" :disabled="!canMetricEdit" @click.stop @change="(v) => toggleMetric(row, v)" />
            </template>
          </el-table-column>
          <template #empty><div class="muted">暂无配置</div></template>
        </el-table>
        <div v-if="seriesCfg.length > 5" class="net-pager">
          <el-pagination small background layout="total, sizes, prev, pager, next"
                         :total="seriesCfg.length" :page-sizes="PAGE_SIZES"
                         :page-size="metricPer" v-model:current-page="metricPage"
                         @size-change="onMetricSize" />
        </div>
      </el-tab-pane>
      <el-tab-pane label="串口配置" name="tty" lazy>
        <div class="tab-bar">
          <el-radio-group v-model="ttyTab" size="small">
            <el-radio-button value="config">已配置 {{ ttys.length }}</el-radio-button>
            <el-radio-button value="unconfig">未配置 {{ unconfigured.length }}</el-radio-button>
          </el-radio-group>
          <span class="spacer" />
          <el-input v-model="ttyQuery" size="small" class="tty-search" placeholder="搜索别名 / 路径" clearable />
          <el-button size="small" @click="loadTtys(true)">刷新</el-button>
          <el-button v-if="canTtyEdit" size="small" @click="manualAddTty">手动添加</el-button>
        </div>
        <div v-show="ttyTab === 'config'">
            <el-table ref="ttyTable" class="row-edit-table" :data="ttyPageRows" size="small" row-key="path" :show-header="!isPhone"
                      @row-click="onTtyRow" @expand-change="onTtyExpand">
              <el-table-column type="expand">
                <template #default="{ row }">
                  <div v-if="ttyExpandedPath === row.path" class="tty-edit" @click.stop>
                    <div class="vform tty-vform">
                      <div class="tty-grid">
                        <div class="vform-row">
                          <span class="vlabel">别名</span>
                          <div class="vcontrol"><el-input v-model="ttyEditing.alias" size="small" :disabled="!canTtyEdit" placeholder="设备内唯一，可留空" /></div>
                        </div>
                        <div class="vform-row">
                          <span class="vlabel">启用</span>
                          <div class="vcontrol">
                            <el-switch v-model="ttyEditing.enabled" :disabled="!canTtyEdit" />
                            <span class="muted">{{ ttyEditing.enabled ? '启用' : '禁用' }}</span>
                          </div>
                        </div>
                        <div class="vform-row span2">
                          <span class="vlabel">路径</span>
                          <div class="vcontrol path-line">
                            <span class="vreadonly mono">{{ row.path }}</span>
                            <el-button size="small" text @click="copyText(row.path, '路径已复制')">复制路径</el-button>
                            <el-button v-if="canTty" size="small" text @click="takeoverTty(row)">强制接管</el-button>
                          </div>
                        </div>
                      <div class="vform-row">
                        <span class="vlabel">波特率</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyEditing.baud" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="b in TTY_BAUDS" :key="b" :label="b" :value="b" />
                          </el-select>
                        </div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">数据位</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyEditing.data_bits" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="b in TTY_DATA_BITS" :key="b" :label="b" :value="b" />
                          </el-select>
                        </div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">校验</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyEditing.parity" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="p in TTY_PARITIES" :key="p.value" :label="p.label" :value="p.value" />
                          </el-select>
                        </div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">停止位</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyEditing.stop_bits" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="b in TTY_STOP_BITS" :key="b" :label="b" :value="b" />
                          </el-select>
                        </div>
                      </div>
                      </div>
                      <div class="vform-actions">
                        <span class="grow" />
                        <el-button v-if="canTtyEdit" size="small" type="danger" plain @click="deleteTty(row)">删除</el-button>
                        <el-button size="small" @click="collapseTtyRow">取消</el-button>
                        <el-button v-if="canTtyEdit" size="small" type="primary" :loading="ttySaving" @click="saveTtyRow">保存并下发</el-button>
                      </div>
                    </div>
                  </div>
                </template>
              </el-table-column>
              <el-table-column v-if="isPhone" min-width="0">
                <template #default="{ row }">
                  <div class="tty-card">
                    <div class="tty-card-top">
                      <b>{{ row.alias || '未命名' }}</b>
                      <el-tag :type="row.enabled ? 'success' : 'info'" size="small">{{ row.enabled ? '启用' : '禁用' }}</el-tag>
                      <span class="grow" />
                      <el-button v-if="!isLocal" size="small" type="primary" link @click.stop="openTtyConsole(row)">调试</el-button>
                    </div>
                    <div class="path" :title="row.path">{{ row.path }}</div>
                    <div class="tty-card-meta">
                      <span>{{ row.baud }} · {{ row.data_bits }}{{ row.parity }}{{ row.stop_bits }}</span>
                      <span class="num">RX {{ ttyRx(row.path) }}</span>
                      <span class="num">TX {{ ttyTx(row.path) }}</span>
                    </div>
                  </div>
                </template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="设备" min-width="180">
                <template #default="{ row }">
                  <b>{{ row.alias || '—' }}</b>
                  <div class="path" :title="row.path">{{ row.path }}</div>
                </template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="状态" width="80">
                <template #default="{ row }">
                  <el-tag :type="row.enabled ? 'success' : 'info'" size="small">{{ row.enabled ? '启用' : '禁用' }}</el-tag>
                </template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="参数" min-width="120">
                <template #default="{ row }">{{ row.baud }} · {{ row.data_bits }}{{ row.parity }}{{ row.stop_bits }}</template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="RX" width="90">
                <template #default="{ row }"><span class="num">{{ ttyRx(row.path) }}</span></template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="TX" width="90">
                <template #default="{ row }"><span class="num">{{ ttyTx(row.path) }}</span></template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="调试" width="70">
                <template #default="{ row }">
                  <el-button v-if="!isLocal" size="small" type="primary" link @click.stop="openTtyConsole(row)">调试</el-button>
                </template>
              </el-table-column>
              <template #empty><div class="muted">暂无已配置串口</div></template>
            </el-table>
            <div v-if="filteredTtys.length > 5" class="net-pager">
              <el-pagination small background layout="total, sizes, prev, pager, next"
                             :total="filteredTtys.length" :page-sizes="PAGE_SIZES"
                             :page-size="ttyPer" v-model:current-page="ttyPage"
                             @size-change="onTtySize" />
            </div>
        </div>
        <div v-show="ttyTab === 'unconfig'">
            <el-table ref="ttyAddTable" class="row-edit-table" :data="ttyAddPageRows" size="small" row-key="path" :show-header="!isPhone"
                      @row-click="onTtyAddRow" @expand-change="onTtyAddExpand">
              <el-table-column type="expand">
                <template #default="{ row }">
                  <div v-if="ttyAddPath === row.path" class="tty-edit" @click.stop>
                    <div class="vform tty-vform">
                      <div class="tty-grid">
                        <div class="vform-row span2">
                          <span class="vlabel">路径</span>
                          <div class="vcontrol"><span class="vreadonly mono">{{ row.path }}</span></div>
                        </div>
                      <div class="vform-row">
                        <span class="vlabel">别名</span>
                        <div class="vcontrol"><el-input v-model="ttyAddForm.alias" size="small" :disabled="!canTtyEdit" placeholder="设备内唯一，可留空" /></div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">启用</span>
                        <div class="vcontrol">
                          <el-switch v-model="ttyAddForm.enabled" :disabled="!canTtyEdit" />
                          <span class="muted">{{ ttyAddForm.enabled ? '启用' : '禁用' }}</span>
                        </div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">波特率</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyAddForm.baud" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="b in TTY_BAUDS" :key="b" :label="b" :value="b" />
                          </el-select>
                        </div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">数据位</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyAddForm.data_bits" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="b in TTY_DATA_BITS" :key="b" :label="b" :value="b" />
                          </el-select>
                        </div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">校验</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyAddForm.parity" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="p in TTY_PARITIES" :key="p.value" :label="p.label" :value="p.value" />
                          </el-select>
                        </div>
                      </div>
                      <div class="vform-row">
                        <span class="vlabel">停止位</span>
                        <div class="vcontrol">
                          <el-select v-model="ttyAddForm.stop_bits" size="small" :disabled="!canTtyEdit">
                            <el-option v-for="b in TTY_STOP_BITS" :key="b" :label="b" :value="b" />
                          </el-select>
                        </div>
                      </div>
                      </div>
                      <div class="vform-actions">
                        <span class="grow" />
                        <el-button size="small" @click="collapseTtyAddRow">取消</el-button>
                        <el-button size="small" type="primary" :loading="ttySaving" @click="saveTtyAdd">添加</el-button>
                      </div>
                    </div>
                  </div>
                </template>
              </el-table-column>
              <el-table-column v-if="isPhone" min-width="0">
                <template #default="{ row }">
                  <div class="tty-card">
                    <div class="tty-card-top">
                      <b class="muted">未配置</b>
                      <span class="grow" />
                      <span class="muted">{{ canTtyEdit ? '点击添加' : '—' }}</span>
                    </div>
                    <div class="path" :title="row.path">{{ row.path }}</div>
                    <div class="tty-card-meta">
                      <span class="num">RX {{ ttyRx(row.path) }}</span>
                      <span class="num">TX {{ ttyTx(row.path) }}</span>
                    </div>
                  </div>
                </template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="设备" min-width="180">
                <template #default="{ row }">
                  <b class="muted">未配置</b>
                  <div class="path" :title="row.path">{{ row.path }}</div>
                </template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="状态" width="80"><span class="muted">未配置</span></el-table-column>
              <el-table-column v-if="!isPhone" label="RX" width="90">
                <template #default="{ row }"><span class="num">{{ ttyRx(row.path) }}</span></template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="TX" width="90">
                <template #default="{ row }"><span class="num">{{ ttyTx(row.path) }}</span></template>
              </el-table-column>
              <el-table-column v-if="!isPhone" label="配置" width="90">
                <template #default="{ row }"><span class="muted">{{ canTtyEdit ? '点击添加' : '—' }}</span></template>
              </el-table-column>
              <template #empty><div class="muted">{{ ttyQuery ? '没有匹配的串口' : '没有未配置的串口' }}</div></template>
            </el-table>
            <div v-if="filteredUnconfigured.length > 5" class="net-pager">
              <el-pagination small background layout="total, sizes, prev, pager, next"
                             :total="filteredUnconfigured.length" :page-sizes="PAGE_SIZES"
                             :page-size="ttyPer" v-model:current-page="ttyAddPage"
                             @size-change="onTtySize" />
            </div>
        </div>
      </el-tab-pane>
    </el-tabs>
  </div>

  <el-dialog v-model="addMetricOpen" title="添加采样指标" width="420px">
    <el-checkbox-group v-model="addMetricPick" class="cand-list">
      <el-checkbox v-for="c in addCandidates" :key="c" :value="c">{{ c }}</el-checkbox>
    </el-checkbox-group>
    <div v-if="!addCandidates.length" class="muted">没有可添加的指标</div>
    <template #footer>
      <el-button @click="addMetricOpen = false">取消</el-button>
      <el-button type="primary" :disabled="!addMetricPick.length" @click="addMetrics">添加</el-button>
    </template>
  </el-dialog>

  <el-dialog v-model="procPickOpen" title="添加进程指标" width="640px">
    <div class="tab-bar">
      <el-input v-model="procPickQuery" size="small" placeholder="搜索进程名或 PID" clearable
                class="proc-pick-query" @keyup.enter="loadProcPick" @clear="loadProcPick" />
      <el-button size="small" @click="loadProcPick">搜索</el-button>
      <span class="spacer" />
      <span class="muted">采样间隔 1 s · 保留 30 分钟 · CPU 为整机占比</span>
    </div>
    <el-table :data="procPickRows" v-loading="procPickLoading" size="small" row-key="pid" max-height="380">
      <el-table-column prop="pid" label="PID" width="82" />
      <el-table-column label="进程" min-width="180" show-overflow-tooltip>
        <template #default="{ row }">
          <b>{{ row.comm }}</b><span class="sub">{{ row.user }}</span>
        </template>
      </el-table-column>
      <el-table-column label="CPU（整机）" width="110" align="right">
        <template #default="{ row }">
          <span class="num">{{ (Number(row.cpu_pct || 0) / Math.max(1, Number(sys && sys.cpu_count) || 1)).toFixed(1) }}%</span>
        </template>
      </el-table-column>
      <el-table-column label="内存" width="100" align="right">
        <template #default="{ row }"><span class="num">{{ kbText(row.rss_kb) }}</span></template>
      </el-table-column>
      <el-table-column label="加入监控" width="168">
        <template #default="{ row }">
          <el-checkbox :model-value="hasProcSeries(row.pid, 'cpu') || isProcPicked(row.pid, 'cpu')"
                       :disabled="hasProcSeries(row.pid, 'cpu')"
                       :title="hasProcSeries(row.pid, 'cpu') ? '已添加，删除请到采样配置' : ''"
                       @change="(v) => toggleProcPick(row, 'cpu', v)">CPU</el-checkbox>
          <el-checkbox :model-value="hasProcSeries(row.pid, 'mem') || isProcPicked(row.pid, 'mem')"
                       :disabled="hasProcSeries(row.pid, 'mem')"
                       :title="hasProcSeries(row.pid, 'mem') ? '已添加，删除请到采样配置' : ''"
                       @change="(v) => toggleProcPick(row, 'mem', v)">内存</el-checkbox>
          <span v-if="hasProcSeries(row.pid, 'cpu') && hasProcSeries(row.pid, 'mem')" class="added">已添加</span>
        </template>
      </el-table-column>
      <template #empty><div class="muted">{{ procPickErr || '没有匹配的进程' }}</div></template>
    </el-table>
    <template #footer>
      <el-button @click="procPickOpen = false">取消</el-button>
      <el-button type="primary" :disabled="!procPickPick.length" @click="addProcMetrics">
        添加{{ procPickPick.length ? ' ' + procPickPick.length + ' 项' : '' }}
      </el-button>
    </template>
  </el-dialog>

  <el-dialog v-model="ttyDialog" :title="ttyEditing.isNew ? '添加串口' : '编辑串口'" width="480px">
    <div class="tty-form">
      <label>别名<el-input v-model="ttyEditing.alias" placeholder="设备内唯一，可留空" /></label>
      <label>路径<el-input v-model="ttyEditing.path" :disabled="!ttyEditing.isNew" placeholder="/dev/ttyS0" /></label>
      <label>波特率
        <el-select v-model="ttyEditing.baud">
          <el-option v-for="b in TTY_BAUDS" :key="b" :label="b" :value="b" />
        </el-select>
      </label>
      <label>数据位
        <el-select v-model="ttyEditing.data_bits">
          <el-option v-for="b in TTY_DATA_BITS" :key="b" :label="b" :value="b" />
        </el-select>
      </label>
      <label>校验
        <el-select v-model="ttyEditing.parity">
          <el-option label="无 (N)" value="N" />
          <el-option label="偶 (E)" value="E" />
          <el-option label="奇 (O)" value="O" />
        </el-select>
      </label>
      <label>停止位
        <el-select v-model="ttyEditing.stop_bits">
          <el-option :label="1" :value="1" />
          <el-option :label="2" :value="2" />
        </el-select>
      </label>
      <label class="check"><el-checkbox v-model="ttyEditing.enabled">启用</el-checkbox></label>
    </div>
    <div class="tty-form-extra">
      <el-button v-if="!ttyEditing.isNew" size="small" @click="copyText(ttyEditing.path, '路径已复制')">复制路径</el-button>
      <el-button v-if="!ttyEditing.isNew && canTty" size="small" @click="takeoverTty(ttyEditing)">强制接管</el-button>
    </div>
    <template #footer>
      <el-button @click="ttyDialog = false">取消</el-button>
      <el-button type="primary" :loading="ttySaving" @click="saveTty">保存并下发</el-button>
    </template>
  </el-dialog>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue'
import { buildTtyOptions } from '@/shared/tty-options.js'
import { useRouter } from 'vue-router'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Api } from '@/shared/api.js'
import { MONITOR_VIEWS } from '@/shared/device-nav.js'
import { can } from '@/shared/store.js'
import { bytes, copyText, cssColor, kbText } from '@/shared/utils.js'
import {
  dropSeries, pullSeriesPoint, seriesPoints as storePoints,
} from '@/shared/metrics.js'

// 监控（曲线 / 采样配置）与串口配置共用一块面板：采样和串口都是「设备资源 ↔ 本机端点」，
// 数据与弹窗都留在组件内，父组件只提供设备、是否当前页签，以及 sysinfo。
const props = defineProps({
  devid: { type: String, required: true },
  // monitor：曲线与采样配置；tty：串口配置（从「串口」页签进来）
  view: { type: String, default: 'monitor' },
  active: { type: Boolean, default: false },
  isLocal: { type: Boolean, default: false },
  isPhone: { type: Boolean, default: false },
  // 串口候选与指标候选都从 sysinfo 来；父组件已经拿到，不再单独查
  sysinfo: { type: Object, default: () => ({}) },
  // 监控子页（曲线 / 采样配置）由 URL 决定；默认曲线不写进 URL
  sub: { type: String, default: '' },
  // 串口候选字典由 DeviceView 统一加载（dictTtys），这里直接复用
  ttyDict: { type: Array, default: () => [] },
})
const emit = defineEmits(['state', 'sub'])

const router = useRouter()
const devid = computed(() => props.devid)
const agentBase = computed(() => '/api/v1/agents/' + encodeURIComponent(props.devid))
const sys = computed(() => props.sysinfo || {})
const isLocal = computed(() => props.isLocal)
const isPhone = computed(() => props.isPhone)
const canTty = computed(() => can('device.tty.write'))
const canMetricEdit = computed(() => !isLocal.value && can('device.metrics.write'))
const canTtyEdit = computed(() => !isLocal.value && can('device.tty.write'))

const seriesCfg = ref([])
const enabledCfg = computed(() => seriesCfg.value.filter((c) => c.enabled))
const unsyncedCount = computed(() => seriesCfg.value.filter((c) => c.enabled && !c.synced).length)
const selected = ref([])
// 上一次选择：用来判断 chip 是被勾上还是被取消，取消进程指标要停采样
const pickedRef = ref([])
const seriesSelectRef = ref(null)
const pullAt = reactive({})
const sampleAuto = ref(false)
let sampleTimer = null
const metricTable = ref(null)

const percentEl = ref(null)
const loadEl = ref(null)
const rateEl = ref(null)
const tempEl = ref(null)
const procCpuEl = ref(null)
const procMemEl = ref(null)
const charts = {}
// chart.js 只在真正要画曲线时加载，概览首屏不背这块代码
let ChartCtor = null
let chartLoading = null
let chartSeq = 0

function loadChart() {
  if (ChartCtor) return Promise.resolve(ChartCtor)
  if (!chartLoading) {
    chartLoading = import('chart.js/auto')
      .then((m) => (ChartCtor = m.default))
      .catch(() => { chartLoading = null; return null })
  }
  return chartLoading
}

// relay 落库的分钟级采样（近 6 小时）：曲线页顶部那条概览，不依赖 agent 的环形缓冲
const histPoints = ref([])
const histErr = ref('')
let histAt = 0
let histTimer = null

// 首次打开监控页时 relay 才订阅这台设备开始采样，第一个点要等 30~60s；
// 页面打开期间自动重试/续订，避免空面板一直停在那里（旧版只拉一次，看起来像功能没了）。
function stopHistTimer() {
  if (histTimer) { clearInterval(histTimer); histTimer = null }
}
function ensureHistTimer() {
  if (histTimer) return
  histTimer = setInterval(() => {
    if (document.hidden || !props.active || props.view !== 'monitor' || tab.value !== 'series') return
    // 还没有点：20s 后重试；已有点：沿用 pullHistory 的 60s 节流自动刷新
    pullHistory(!histPoints.value.length)
  }, 20000)
}

function histPath(key) {
  const pts = histPoints.value
  if (!pts.length) return ''
  const t0 = Number(pts[0].ts) || 0
  const t1 = Number(pts[pts.length - 1].ts) || 0
  const span = Math.max(1, t1 - t0)
  const out = []
  for (const p of pts) {
    const x = ((Number(p.ts) - t0) / span) * 600
    let v
    if (key === 'cpu') v = Number(p.cpu) || 0
    else v = p.mem_total > 0 ? (Number(p.mem) / Number(p.mem_total)) * 100 : 0
    v = Math.max(0, Math.min(100, v))
    out.push(x.toFixed(1) + ',' + (110 - v).toFixed(1))
  }
  return out.join(' ')
}
const histCpuPath = computed(() => histPath('cpu'))
const histMemPath = computed(() => histPath('mem'))
const histPeak = computed(() => {
  let cpu = 0
  let mem = 0
  for (const p of histPoints.value) {
    cpu = Math.max(cpu, Number(p.cpu) || 0)
    if (p.mem_total > 0) mem = Math.max(mem, (Number(p.mem) / Number(p.mem_total)) * 100)
  }
  return { cpu: cpu.toFixed(1), memPct: mem.toFixed(1) }
})

async function pullHistory(force = false) {
  if (isLocal.value || !devid.value) return
  const now = Date.now()
  if (!force && now - histAt < 60000) return   // 分钟级数据，一分钟内不重复拉
  histAt = now
  try {
    const to = now
    const from = to - 6 * 3600 * 1000
    const r = await Api.get('/api/v1/agents/' + encodeURIComponent(devid.value) +
      '/metrics/history?from=' + from + '&to=' + to + '&step=60')
    histPoints.value = (r && r.points) || []
    histErr.value = ''
  } catch (e) {
    histErr.value = '历史数据不可用'
  }
}

const monitorView = ref(props.sub === 'metric' ? 'metric' : 'series')
// 当前子页：series 曲线 / metric 采样配置 / tty 串口配置（从「串口」页签进来）
const tab = ref(props.view === 'tty' ? 'tty' : 'series')

function setMonitorView(v) {
  monitorView.value = v === 'metric' ? 'metric' : 'series'
  tab.value = monitorView.value
  if (monitorView.value === 'series') refreshSeriesView()
}

// URL 是子页的唯一来源：前进/后退改 ?sub= 时同步分段控件
watch(() => props.sub, (v) => {
  if (props.view !== 'monitor') return
  const next = v === 'metric' ? 'metric' : 'series'
  if (next === monitorView.value) return
  monitorView.value = next
  tab.value = next
  if (next === 'series') refreshSeriesView()
})

watch(monitorView, (v) => {
  const want = v === 'metric' ? 'metric' : ''
  if (want !== (props.sub || '')) emit('sub', want)
})

const obsTab = ref('series')

const addMetricOpen = ref(false)
const addMetricPick = ref([])
const procPickOpen = ref(false)
const procPickQuery = ref('')
const procPickRows = ref([])
const procPickLoading = ref(false)
const procPickPick = ref([])
const procPickErr = ref('')
// pid -> comm：刚加入的进程还没采到点时，chip/图例先用弹窗里的进程名
const procNames = reactive({})
let procPullTimer = null

const ttys = ref([])
const ttyDisc = ref([])
const ttyLoaded = ref(false)
const ttyTab = ref('config')
const ttyQuery = ref('')
const ttyDialog = ref(false)
const ttySaving = ref(false)
const ttyTable = ref(null)
const ttyAddTable = ref(null)
const ttyExpandedPath = ref('')
const ttyAddPath = ref('')
const ttyPage = ref(1)
const ttyAddPage = ref(1)
const ttyPer = ref(10)
const metricPage = ref(1)
const metricPer = ref(10)
const TTY_BAUDS = [1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600]
const TTY_DATA_BITS = [5, 6, 7, 8]
const TTY_PARITIES = [
  { label: '无 (N)', value: 'N' },
  { label: '偶 (E)', value: 'E' },
  { label: '奇 (O)', value: 'O' },
]
const TTY_STOP_BITS = [1, 2]
function ttyDefaults() {
  return { alias: '', baud: 115200, data_bits: 8, parity: 'N', stop_bits: 1, enabled: true }
}
const ttyEditing = reactive({
  isNew: true, path: '', ...ttyDefaults(), roles: 'operator,manager,admin',
})
const ttyAddForm = reactive(ttyDefaults())

const ttyOptions = computed(() => buildTtyOptions(
  props.ttyDict, ttys.value, ttyDisc.value, (sys.value && sys.value.serial) || [],
))

const ttySerial = computed(() => {
  const map = {}
  ;((sys.value && sys.value.serial) || []).forEach((x) => { map[x.path] = x })
  return map
})
const configuredPaths = computed(() => new Set(ttys.value.map((t) => t.path)))
const unconfigured = computed(() => ttyDisc.value.filter((d) => !configuredPaths.value.has(d.path)))
const ttyQ = computed(() => ttyQuery.value.trim().toLowerCase())
const filteredTtys = computed(() => ttys.value.filter((t) => {
  if (!ttyQ.value) return true
  return (t.alias || '').toLowerCase().includes(ttyQ.value) || (t.path || '').toLowerCase().includes(ttyQ.value)
}))
const filteredUnconfigured = computed(() => unconfigured.value.filter((d) => {
  if (!ttyQ.value) return true
  return (d.path || '').toLowerCase().includes(ttyQ.value)
}))
const ttyPageRows = computed(() => filteredTtys.value.slice((ttyPage.value - 1) * ttyPer.value, ttyPage.value * ttyPer.value))
const ttyAddPageRows = computed(() => filteredUnconfigured.value.slice((ttyAddPage.value - 1) * ttyPer.value, ttyAddPage.value * ttyPer.value))
const metricPageRows = computed(() => seriesCfg.value.slice((metricPage.value - 1) * metricPer.value, metricPage.value * metricPer.value))
watch(() => [filteredTtys.value.length, filteredUnconfigured.value.length, seriesCfg.value.length], () => {
  const clamp = (page, total, per) => Math.max(1, Math.min(page, Math.ceil(total / per) || 1))
  ttyPage.value = clamp(ttyPage.value, filteredTtys.value.length, ttyPer.value)
  ttyAddPage.value = clamp(ttyAddPage.value, filteredUnconfigured.value.length, ttyPer.value)
  metricPage.value = clamp(metricPage.value, seriesCfg.value.length, metricPer.value)
})
const addCandidates = computed(() => {
  const existing = new Set(seriesCfg.value.map((c) => c.series))
  const out = ['cpu', 'mem', 'load', 'temp']
  ;((sys.value && sys.value.nics) || []).forEach((n) => { if (n.name) out.push('net:' + n.name) })
  const paths = new Set()
  ;((sys.value && sys.value.serial) || []).forEach((s) => paths.add(s.path))
  ttys.value.forEach((t) => paths.add(t.path))
  ttyDisc.value.forEach((d) => paths.add(d.path))
  paths.forEach((p) => {
    const b = String(p).split('/').pop()
    if (b && b.startsWith('tty')) out.push('serial:' + b)
  })
  return [...new Set(out)].filter((x) => !existing.has(x))
})

// ---------------------------------------------------------------- 概览

function procSeriesParts(name) {
  const m = /^proc:(\d+):(cpu|mem)$/.exec(String(name || ''))
  return m ? { pid: m[1], kind: m[2] } : null
}
function unitHasPoints(u) {
  return selected.value.some((s) => unitOf(s) === u && seriesPoints(s).length > 0)
}

function seriesLabel(name) {
  const p = procSeriesParts(name)
  if (!p) return name
  const pts = seriesPoints(name)
  let comm = procNames[p.pid] || ''
  for (let i = pts.length - 1; i >= 0; i--) {
    if (pts[i] && pts[i].name) { comm = String(pts[i].name); break }
  }
  return (comm ? comm + '[' + p.pid + ']' : 'PID ' + p.pid) + (p.kind === 'cpu' ? ' CPU' : ' 内存')
}
function unitOf(name) {
  const p = procSeriesParts(name)
  // 进程曲线单独一张图，避免被系统内存的 50% 压成贴底的直线
  if (p) return p.kind === 'cpu' ? 'proc-cpu' : 'proc-mem'
  if (name === 'cpu' || name === 'mem') return 'percent'
  if (name === 'load') return 'load'
  if (name === 'temp') return 'temp'
  return 'rate'
}
function unitLabel(name) {
  return {
    percent: '百分比', load: '负载', rate: '速率', temp: '温度',
    'proc-cpu': 'CPU %', 'proc-mem': '内存 %',
  }[unitOf(name)]
}
function hasUnit(u) {
  return selected.value.some((s) => unitOf(s) === u)
}
function dur(c) {
  const sec = (Number(c.interval_sec) || 1) * (Number(c.points) || 0)
  if (sec >= 3600) return (sec / 3600).toFixed(sec % 3600 ? 1 : 0) + ' h'
  if (sec >= 60) return Math.round(sec / 60) + ' m'
  return sec + ' s'
}
function metricHint(row) {
  if (!row.enabled) return '已禁用，不参与采样'
  return row.synced ? '已下发并确认' : '已下发，等待 agent 确认'
}


async function fetchSeriesCfg() {
  try {
    const list = await Api.get(agentBase.value + '/metrics/series/config')
    seriesCfg.value = Array.isArray(list) ? list : []
  } catch (e) {
    seriesCfg.value = []
  }
}

function seriesSelKey() {
  return 'rtunnel.device.series.' + (devid.value || 'local')
}

// 进程指标是用户显式添加的，默认就要显示；其它指标没有选择记录时仍只默认 cpu/mem
function pickSeries() {
  const enabled = enabledCfg.value.map((c) => c.series)
  const prefer = enabled.filter((s) => s === 'cpu' || s === 'mem' || s.startsWith('proc:'))
  selected.value = prefer.length ? prefer : enabled.slice(0, 1)
  pickedRef.value = [...selected.value]
}

function loadSeriesSelection() {
  const enabled = enabledCfg.value.map((c) => c.series)
  let saved = null
  try { saved = JSON.parse(localStorage.getItem(seriesSelKey()) || 'null') } catch (e) { saved = null }
  if (!Array.isArray(saved)) return false
  const keep = saved.filter((s) => enabled.includes(s))
  if (!keep.length) return false
  selected.value = [...new Set(keep)]
  pickedRef.value = [...selected.value]
  return true
}

function saveSeriesSelection() {
  try { localStorage.setItem(seriesSelKey(), JSON.stringify(selected.value)) } catch (e) { /* ignore */ }
}

function syncSeriesSelection() {
  const enabled = enabledCfg.value.map((c) => c.series)
  selected.value = selected.value.filter((s) => enabled.includes(s))
  if (!selected.value.length) pickSeries()
  pickedRef.value = [...selected.value]
  saveSeriesSelection()
}

function seriesPoints(name) {
  return storePoints(devid.value, name)
}

function valueArray(name, points) {
  if (unitOf(name) !== 'rate') {
    return points.map((p) => [Number(p.ts), Number(p.v) || 0])
  }
  let prx = 0
  let ptx = 0
  let pts = 0
  const rx = []
  const tx = []
  points.forEach((p) => {
    const t = Number(p.ts) || 0
    const dt = pts ? Math.max(1, t - pts) / 1000 : 1
    rx.push([t, pts ? Math.max(0, (Number(p.rx) - prx) / dt) : 0])
    tx.push([t, pts ? Math.max(0, (Number(p.tx) - ptx) / dt) : 0])
    prx = Number(p.rx) || 0
    ptx = Number(p.tx) || 0
    pts = t
  })
  return { rx, tx }
}

async function pullSeriesNames(names, full) {
  await Promise.all(names.map((name) => pullSeriesPoint(agentBase.value, devid.value, name, full)))
}

async function pullSeries(full) {
  const names = selected.value.filter(Boolean)
  if (!names.length) {
    renderCharts()
    return
  }
  await pullSeriesNames(names, full)
  const now = Date.now()
  names.forEach((n) => { pullAt[n] = now })
  await nextTick()
  renderCharts()
}

// 取消进程指标 chip 等于停止该进程采样：下发 enabled=false，agent 会同时清掉
// 环形缓冲和 CPU 增量状态。系统指标是设备基础采样，取消只隐藏曲线。
async function setProcSampling(names, enable) {
  const wanted = (names || []).filter((s) => String(s).startsWith('proc:'))
  if (!wanted.length) return false
  let dirty = false
  const list = seriesCfg.value.map((c) => {
    if (!wanted.includes(c.series) || !!c.enabled === enable) return c
    dirty = true
    return Object.assign({}, c, { enabled: enable })
  })
  if (!dirty) return false
  try {
    await putSeriesConfig(list)
  } catch (e) {
    ElMessage.error((enable ? '恢复' : '停止') + '进程采样失败：' + e.message)
    return false
  }
  await fetchSeriesCfg()
  if (!enable) {
    // 只清曲线数据；进程名保留，采样配置里还能认出是哪一项
    wanted.forEach((s) => {
      dropSeries(devid.value, s)
      delete pullAt[s]
    })
  }
  return true
}

async function onSeriesPick(val) {
  const next = Array.isArray(val) ? val.slice() : selected.value.slice()
  const prev = pickedRef.value
  const removed = prev.filter((s) => !next.includes(s))
  const added = next.filter((s) => !prev.includes(s))
  pickedRef.value = next
  saveSeriesSelection()
  // 本地页没有写接口，chip 只控制显示，不改设备采样
  if (canMetricEdit.value) {
    if (await setProcSampling(removed, false)) ElMessage.success('已停止进程采样并释放缓存')
    await setProcSampling(added, true)
  }
  await pullSeries(true)
}

function selectAllSeries() {
  selected.value = enabledCfg.value.map((c) => c.series)
  pickedRef.value = [...selected.value]
  saveSeriesSelection()
  pullSeries(true)
}

async function clearSeries() {
  const prev = pickedRef.value
  selected.value = []
  pickedRef.value = []
  saveSeriesSelection()
  if (canMetricEdit.value && await setProcSampling(prev, false)) ElMessage.success('已停止进程采样并释放缓存')
  renderCharts()
}

function onSampleAuto() {
  stopSample()
  if (sampleAuto.value) sampleTimer = setInterval(sampleTick, 1000)
}

async function sampleTick() {
  if (!sampleAuto.value || document.hidden) return
  const now = Date.now()
  const due = selected.value.filter((name) => {
    const cfg = seriesCfg.value.find((c) => c.series === name)
    if (!cfg) return false
    return now - (pullAt[name] || 0) >= Math.max(1, Number(cfg.interval_sec) || 5) * 1000
  })
  if (!due.length) return
  due.forEach((n) => { pullAt[n] = now })
  await pullSeriesNames(due, false)
  renderCharts()
}

function stopSample() {
  if (sampleTimer) {
    clearInterval(sampleTimer)
    sampleTimer = null
  }
}

// 每次画图时读一次变量；主题切换会发 rt-theme 事件触发重画
function palette() {
  return [
    cssColor('--chart-cpu', '#4a9eff'),
    cssColor('--chart-mem', '#f5a623'),
    cssColor('--chart-ok', '#57ab5a'),
    cssColor('--chart-alt', '#b083f0'),
    cssColor('--chart-danger', '#e5534b'),
  ]
}

async function renderCharts() {
  const unitsAll = ['percent', 'load', 'rate', 'temp', 'proc-cpu', 'proc-mem']
  const groups = { percent: [], load: [], rate: [], temp: [], 'proc-cpu': [], 'proc-mem': [] }
  selected.value.forEach((s) => groups[unitOf(s)].push(s))
  const els = {
    percent: percentEl.value, load: loadEl.value, rate: rateEl.value, temp: tempEl.value,
    'proc-cpu': procCpuEl.value, 'proc-mem': procMemEl.value,
  }
  const units = unitsAll.filter((u) => els[u] && groups[u].length)
  if (!units.length) {
    chartSeq++
    for (const unit of unitsAll) {
      if (charts[unit]) {
        charts[unit].destroy()
        delete charts[unit]
      }
    }
    return
  }
  const seq = ++chartSeq
  const Chart = await loadChart()
  // 加载期间又触发了新的绘制，交给最后一次
  if (!Chart || seq !== chartSeq) return
  for (const unit of units) {
    const el = els[unit]
    if (charts[unit]) {
      charts[unit].destroy()
      delete charts[unit]
    }
    const tsSet = new Set()
    const data = {}
    groups[unit].forEach((name) => {
      const v = valueArray(name, seriesPoints(name))
      data[name] = v
      if (Array.isArray(v)) v.forEach((x) => tsSet.add(x[0]))
      else {
        v.rx.forEach((x) => tsSet.add(x[0]))
        v.tx.forEach((x) => tsSet.add(x[0]))
      }
    })
    const labels = [...tsSet].sort((a, b) => a - b)
    const idx = new Map(labels.map((t, i) => [t, i]))
    const put = (arr) => {
      const out = new Array(labels.length).fill(null)
      arr.forEach((x) => {
        const i = idx.get(x[0])
        if (i !== undefined) out[i] = x[1]
      })
      return out
    }
    const datasets = []
    const colors = palette()
    groups[unit].forEach((name, si) => {
      const color = colors[si % colors.length]
      const v = data[name]
      if (Array.isArray(v)) {
        datasets.push({
          label: seriesLabel(name), data: put(v), borderColor: color, backgroundColor: color + '1f',
          borderWidth: 2, pointRadius: 0, fill: true, tension: 0.2,
        })
      } else {
        datasets.push({ label: seriesLabel(name) + ' RX', data: put(v.rx), borderColor: color, borderWidth: 2, pointRadius: 0 })
        datasets.push({
          label: seriesLabel(name) + ' TX', data: put(v.tx), borderColor: color, borderDash: [4, 3],
          borderWidth: 2, pointRadius: 0,
        })
      }
    })
    charts[unit] = new Chart(el.getContext('2d'), {
      type: 'line',
      data: {
        labels: labels.map((t) => new Date(t).toLocaleTimeString('zh-CN', { hour12: false })),
        datasets,
      },
      options: {
        animation: false,
        responsive: true,
        maintainAspectRatio: false,
        interaction: { mode: 'index', intersect: false },
        plugins: { legend: { display: true, labels: { boxWidth: 10 } } },
        scales: { x: { display: false }, y: { beginAtZero: true, ticks: { maxTicksLimit: 4 } } },
      },
    })
  }
}


function onMetricSize(size) {
  metricPer.value = Number(size) || 10
  metricPage.value = 1
}

function onTtySize(size) {
  ttyPer.value = Number(size) || 10
  ttyPage.value = 1
  ttyAddPage.value = 1
}

function refreshSeriesView() {
  nextTick(() => { renderCharts() })
}

function onObsTab(name) {
  // 切回曲线时 canvas 可能刚从 display:none 恢复，尺寸为 0，需要重画
  if (name === 'series') {
    refreshSeriesView()
    pullHistory()
  }
}


function onMetricRow(row) {
  metricTable.value && metricTable.value.toggleRowExpansion(row)
}

function putSeriesConfig(list) {
  return Api.put(agentBase.value + '/metrics/series/config',
    list.map((c) => ({
      series: c.series,
      enabled: !!c.enabled,
      interval_sec: Number(c.interval_sec) || 5,
      points: Number(c.points) || 720,
    })))
}

async function saveMetricList(list) {
  try {
    await putSeriesConfig(list)
    await fetchSeriesCfg()
    syncSeriesSelection()
    await pullSeries(true)
    ElMessage.success('采样配置已下发')
    return true
  } catch (e) {
    ElMessage.error('保存失败：' + e.message)
    return false
  }
}

async function saveMetricRow(row) {
  await saveMetricList(seriesCfg.value.map((c) => (c.series === row.series ? row : c)))
}

async function toggleMetric(row, v) {
  row.enabled = v
  await saveMetricList(seriesCfg.value.map((c) => (c.series === row.series ? Object.assign({}, c, { enabled: v }) : c)))
}

async function deleteMetric(row) {
  try {
    await ElMessageBox.confirm('确定删除指标 ' + seriesLabel(row.series) + '？', '删除指标', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch (e) { return }
  await saveMetricList(seriesCfg.value.filter((c) => c.series !== row.series))
}

async function cancelMetric() {
  await fetchSeriesCfg()
  syncSeriesSelection()
}

function procSeriesName(pid, kind) {
  return 'proc:' + pid + ':' + kind
}
function hasProcSeries(pid, kind) {
  return seriesCfg.value.some((c) => c.series === procSeriesName(pid, kind))
}
function isProcPicked(pid, kind) {
  return procPickPick.value.includes(procSeriesName(pid, kind))
}

function openProcPick() {
  seriesSelectRef.value && seriesSelectRef.value.blur()
  procPickOpen.value = true
  procPickQuery.value = ''
  procPickPick.value = []
  procPickErr.value = ''
  loadProcPick()
}

async function loadProcPick() {
  if (!can('device.proc.read')) {
    procPickRows.value = []
    procPickErr.value = '当前账号没有进程读取权限'
    return
  }
  procPickLoading.value = true
  procPickErr.value = ''
  try {
    const q = encodeURIComponent(procPickQuery.value.trim())
    const r = await Api.get(agentBase.value + '/procs?sort=cpu&dir=-1&q=' + q +
      '&kernel=0&page=1&page_size=50')
    procPickRows.value = (r && r.entries) || []
  } catch (e) {
    procPickRows.value = []
    procPickErr.value = '进程列表加载失败：' + e.message
  } finally {
    procPickLoading.value = false
  }
}

function toggleProcPick(row, kind, v) {
  if (hasProcSeries(row.pid, kind)) return
  if (row.comm) procNames[row.pid] = row.comm
  const name = procSeriesName(row.pid, kind)
  const set = new Set(procPickPick.value)
  if (v) set.add(name)
  else set.delete(name)
  procPickPick.value = [...set]
}

async function addProcMetrics() {
  const picked = procPickPick.value.filter(Boolean)
  if (!picked.length) return
  // 进程曲线默认 1 s 一个点、保留 30 分钟，够看清尖峰
  const list = seriesCfg.value.concat(picked.map((s) => ({
    series: s, enabled: true, interval_sec: 1, points: 1800,
  })))
  procPickOpen.value = false
  if (!(await saveMetricList(list))) return
  selected.value = [...new Set(selected.value.concat(picked))]
  pickedRef.value = [...selected.value]
  saveSeriesSelection()
  await pullSeries(true)
  // 下发后 agent 要等下一个采样点；补拉两次，曲线不用等用户点“全量”
  if (procPullTimer) clearTimeout(procPullTimer)
  procPullTimer = setTimeout(async () => {
    procPullTimer = null
    if (!props.active || props.view !== 'monitor') return
    await pullSeries(false)
    procPullTimer = setTimeout(() => {
      procPullTimer = null
      if (props.active && props.view === 'monitor') pullSeries(false)
    }, 3000)
  }, 2200)
}

function openAddMetric() {
  addMetricPick.value = []
  addMetricOpen.value = true
  // 串口候选来自已配置/已发现的串口，打开弹窗时再拉一次
  loadTtys()
}

async function addMetrics() {
  const picked = addMetricPick.value
  if (!picked.length) return
  const list = seriesCfg.value.concat(picked.map((s) => ({ series: s, enabled: true, interval_sec: 5, points: 720 })))
  addMetricOpen.value = false
  await saveMetricList(list)
}


function ttyRx(path) {
  const x = ttySerial.value[path]
  return x ? bytes(x.rx) : '—'
}
function ttyTx(path) {
  const x = ttySerial.value[path]
  return x ? bytes(x.tx) : '—'
}

async function loadTtys(force) {
  if (force) {
    ttyExpandedPath.value = ''
    ttyAddPath.value = ''
  }
  if (ttyLoaded.value && !force) return
  try {
    const list = await Api.get(agentBase.value + '/ttys')
    ttys.value = Array.isArray(list) ? list : []
  } catch (e) {
    ttys.value = []
  }
  if (canTtyEdit.value || isLocal.value) {
    try {
      const d = await Api.get(agentBase.value + '/ttys/discovered')
      ttyDisc.value = Array.isArray(d) ? d : []
    } catch (e) {
      ttyDisc.value = []
    }
  } else {
    ttyDisc.value = []
  }
  ttyLoaded.value = true
}

function fillTtyEditing(row) {
  Object.assign(ttyEditing, ttyDefaults(), {
    isNew: false,
    path: row.path || '',
    alias: row.alias || '',
    baud: Number(row.baud) || 115200,
    data_bits: Number(row.data_bits) || 8,
    parity: row.parity || 'N',
    stop_bits: Number(row.stop_bits) || 1,
    enabled: !!row.enabled,
    roles: row.roles || 'operator,manager,admin',
  })
}

function onTtyRow(row) {
  if (ttyTable.value) ttyTable.value.toggleRowExpansion(row)
}

// 同时只展开一行；取消时不清空正在编辑的副本，避免刚点开就丢数据
function expandTtyRow(tableRef, openPathRef, row, expanded, onOpen) {
  const open = (expanded || []).some((r) => r.path === row.path)
  if (!open) {
    if (openPathRef.value === row.path) openPathRef.value = ''
    return
  }
  for (const r of expanded || []) {
    if (r.path !== row.path && tableRef.value) tableRef.value.toggleRowExpansion(r, false)
  }
  openPathRef.value = row.path
  if (onOpen) onOpen()
}

function onTtyExpand(row, expanded) {
  expandTtyRow(ttyTable, ttyExpandedPath, row, expanded, () => fillTtyEditing(row))
}

function collapseTtyRow() {
  const row = filteredTtys.value.find((r) => r.path === ttyExpandedPath.value)
  if (row && ttyTable.value) ttyTable.value.toggleRowExpansion(row, false)
  ttyExpandedPath.value = ''
}

function resetTtyAdd() {
  Object.assign(ttyAddForm, ttyDefaults())
}

function onTtyAddRow(row) {
  if (ttyAddTable.value) ttyAddTable.value.toggleRowExpansion(row)
}

function onTtyAddExpand(row, expanded) {
  expandTtyRow(ttyAddTable, ttyAddPath, row, expanded, resetTtyAdd)
}

function collapseTtyAddRow() {
  const row = filteredUnconfigured.value.find((r) => r.path === ttyAddPath.value)
  if (row && ttyAddTable.value) ttyAddTable.value.toggleRowExpansion(row, false)
  ttyAddPath.value = ''
}

function manualAddTty() {
  collapseTtyRow()
  collapseTtyAddRow()
  Object.assign(ttyEditing, ttyDefaults(), { isNew: true, path: '', roles: 'operator,manager,admin' })
  ttyDialog.value = true
}

async function putTty(cfg) {
  const path = String(cfg.path || '').trim()
  const alias = String(cfg.alias || '').trim()
  if (!path || path[0] !== '/') {
    ElMessage.error('路径必须以 / 开头')
    return false
  }
  if (alias && !/^[A-Za-z0-9_-]{1,32}$/.test(alias)) {
    ElMessage.error('别名只能包含字母、数字、下划线和短横线')
    return false
  }
  ttySaving.value = true
  try {
    await Api.put(agentBase.value + '/ttys', {
      path,
      alias,
      enabled: !!cfg.enabled,
      baud: cfg.baud,
      data_bits: cfg.data_bits,
      parity: cfg.parity,
      stop_bits: cfg.stop_bits,
      roles: cfg.roles || 'operator,manager,admin',
    })
    ElMessage.success('串口配置已下发')
    return true
  } catch (e) {
    ElMessage.error('保存失败：' + e.message)
    return false
  } finally {
    ttySaving.value = false
  }
}

async function saveTtyRow() {
  if (!(await putTty(ttyEditing))) return
  collapseTtyRow()
  await loadTtys(true)
}

async function saveTtyAdd() {
  if (!(await putTty(Object.assign({ path: ttyAddPath.value }, ttyAddForm)))) return
  collapseTtyAddRow()
  await loadTtys(true)
}

async function saveTty() {
  if (!(await putTty(ttyEditing))) return
  ttyDialog.value = false
  await loadTtys(true)
}

async function deleteTty(row) {
  try {
    await ElMessageBox.confirm('确定删除 ' + (row.alias || row.path) + ' 的串口配置？', '删除串口配置', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch (e) { return }
  try {
    await Api.del(agentBase.value + '/ttys?path=' + encodeURIComponent(row.path))
    if (ttyExpandedPath.value === row.path) collapseTtyRow()
    await loadTtys(true)
    ElMessage.success('已删除')
  } catch (e) {
    ElMessage.error('删除失败：' + e.message)
  }
}

async function takeoverTty(row) {
  const name = row.alias || row.path
  try {
    const r = await ElMessageBox.prompt('会断开当前会话，输入别名确认：' + name, '强制接管', {
      confirmButtonText: '接管', cancelButtonText: '取消',
    })
    if (String(r.value || '') !== name) {
      ElMessage.warning('输入不一致，已取消')
      return
    }
  } catch (e) { return }
  router.push({
    path: '/tty/' + encodeURIComponent(devid.value) + '/' + encodeURIComponent(name),
    query: { takeover: '1' },
  })
}

// 普通收发走插件里的串口控制台（HEX/CRLF 都在那里），/tty 只留给「强制接管」
function openTtyConsole(row) {
  router.push({
    path: '/agents/' + encodeURIComponent(devid.value),
    query: { tab: 'plugins', plugin: 'sysop-dev', group: 'serial' },
  })
}

// ---------------------------------------------------------------- 生命周期
let ready = false

function emitState() {
  // 父组件的「导出 JSON」和串口候选需要这两份列表，回传引用即可
  emit('state', { series: seriesCfg.value, ttys: ttys.value, discovered: ttyDisc.value })
}

async function activate() {
  if (!ready) {
    ready = true
    await fetchSeriesCfg()
    if (!loadSeriesSelection()) pickSeries()
    emitState()
  }
  if (props.view === 'tty') {
    tab.value = 'tty'
    loadTtys()
    return
  }
  tab.value = monitorView.value
  if (tab.value === 'metric') {
    refreshSeriesView()
    return
  }
  await pullSeries(true)
  pullHistory()
  ensureHistTimer()
  if (sampleAuto.value) onSampleAuto()
}

// 父组件的「刷新 / 自动刷新」只拉设备快照；监控页要在自己的采样间隔之外再补一次
function refresh(silent) {
  if (props.view !== 'monitor' || tab.value !== 'series') return Promise.resolve()
  return pullSeries(!silent)
}
defineExpose({ refresh })

watch(() => props.active, (on) => {
  if (!on) {
    stopSample()
    stopHistTimer()
    return
  }
  activate()
})

// 同一个组件承载两个主页签：从「串口」切回「监控」时不重新拉配置，只重画
watch(() => props.view, (v) => {
  if (!props.active) return
  if (v === 'tty') {
    tab.value = 'tty'
    loadTtys()
    return
  }
  tab.value = monitorView.value
  if (tab.value === 'series') refreshSeriesView()
})

watch([seriesCfg, ttys], emitState)

// 深浅色/主题色切换后重画曲线；canvas 不会自己跟 CSS 变量走
function onThemeChange() {
  renderCharts()
}

onMounted(() => {
  window.addEventListener('rt-theme', onThemeChange)
  if (props.active) activate()
})
onBeforeUnmount(() => {
  window.removeEventListener('rt-theme', onThemeChange)
  stopSample()
  stopHistTimer()
  if (procPullTimer) { clearTimeout(procPullTimer); procPullTimer = null }
  Object.values(charts).forEach((c) => { try { c.destroy() } catch (e) { /* 已销毁 */ } })
})
</script>

<style scoped>
.monitor-switch { margin-bottom: 12px; }

.feat-tabs.hide-nav > :deep(.el-tabs__header) { display: none; }
.feat-tabs.hide-nav :deep(.el-tabs__content) { padding-top: 0; }

.chart-box { margin-top: 12px; height: 200px; position: relative; display: flex; flex-direction: column; }
.chart-title { flex: none; font-size: 12px; color: var(--el-text-color-secondary); margin-bottom: 4px; }
.chart-box canvas { flex: 1 1 auto; min-height: 0; }
.chart-empty {
  position: absolute; left: 0; right: 0; top: 30px; bottom: 0;
  display: flex; align-items: center; justify-content: center;
  font-size: 12px; color: var(--el-text-color-secondary); pointer-events: none;
}
.series-bar { display: flex; align-items: flex-start; gap: 10px; margin: 0 0 12px; }
.series-label { flex: none; font-size: 12px; line-height: 30px; color: var(--el-text-color-secondary); }
.series-select { flex: 1; min-width: 0; }
.series-pop-head { margin-bottom: 8px; font-size: 12px; color: var(--el-text-color-secondary); }
.series-pop-actions { display: flex; justify-content: flex-end; gap: 4px; }
.series-tip { margin: -4px 0 10px; font-size: 12px; color: var(--el-text-color-secondary); }
.proc-pick-query { width: 240px; }
.added { margin-left: 6px; font-size: 11px; color: var(--el-text-color-secondary); }

.sub { margin-left: 6px; font-size: 11px; color: var(--el-text-color-secondary); }
.num { font-variant-numeric: tabular-nums; }
.grow { flex: 1; }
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
.metric-form .vlabel { width: 96px; }
.metric-card { padding: 2px 0; }
.metric-card-top { display: flex; align-items: center; gap: 6px; }
.metric-card-meta { margin-top: 3px; font-size: 12px; color: var(--el-text-color-secondary); }
.metric-card-sub { display: flex; align-items: center; gap: 8px; }
.metric-card-sub .sync { flex: none; }

.tty-edit { padding: 6px 12px 12px 42px; }
.tty-vform { max-width: 100%; }
.tty-grid { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 8px 28px; align-items: start; }
.tty-grid .span2 { grid-column: 1 / -1; }
.tty-grid .vform-row + .vform-row { margin-top: 0; }
.tty-grid .path-line { flex-wrap: wrap; }
.tty-vform .vcontrol > .el-select { width: 200px; max-width: 100%; }
.path-line { flex-wrap: wrap; gap: 2px 8px; }
.path-line .el-button + .el-button { margin-left: 0; }
.tty-card { padding: 2px 0; }
.tty-card-top { display: flex; align-items: center; gap: 8px; }
.tty-card-meta { display: flex; flex-wrap: wrap; gap: 4px 12px; margin-top: 3px; font-size: 12px; color: var(--el-text-color-secondary); }
.tty-search { width: 190px; }
.path { font-size: 11px; color: var(--el-text-color-secondary); overflow: hidden; text-overflow: ellipsis; }
.cand-list { display: flex; flex-direction: column; gap: 4px; }
.tty-form { display: grid; grid-template-columns: 1fr 1fr; gap: 12px 16px; }
.tty-form > label { display: flex; flex-direction: column; gap: 5px; font-size: 12px; color: var(--el-text-color-secondary); }
.tty-form > label.check { flex-direction: row; align-items: center; }
.tty-form-extra { display: flex; gap: 8px; margin-top: 12px; }

@media (max-width: 899px) {
  .tty-grid { grid-template-columns: 1fr; }
  .tty-grid .span2 { grid-column: auto; }
}
@media (max-width: 599px) {
  .tty-search { width: 100%; }
  .tty-form { grid-template-columns: 1fr; }
  .metric-edit, .tty-edit { padding-left: 12px; }
  .series-bar { gap: 8px; }
  .series-label { line-height: 28px; }
  .row-edit-table :deep(.el-table__body colgroup col:first-child),
  .row-edit-table :deep(.el-table__header colgroup col:first-child) { width: 30px !important; }
  .row-edit-table :deep(.el-table__expand-column) { width: 30px !important; padding: 0 !important; vertical-align: top; }
  .row-edit-table :deep(.el-table__expand-column .cell) { display: flex; align-items: flex-start; justify-content: center; width: 30px; padding: 8px 0 0; }
  .row-edit-table :deep(.el-table__expand-icon) { margin-top: 0; }
}
</style>

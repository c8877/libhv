<template>
  <div class="peri-group">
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
          <span class="mono">bus {{ row.bus }} · cs {{ row.cs >= 0 ? row.cs : '—' }}</span>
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
  </div>
</template>

<script setup>
import { computed, onMounted, reactive, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { useRouter } from 'vue-router'
import { Api } from '@/shared/api.js'
import { bytes } from '@/shared/utils.js'
import AsyncState from '@/components/AsyncState.vue'

// 外设是设备资源的一类：串口 / GPIO / USB / 4G / Wi-Fi / 蓝牙 / I2C / SPI。
// 没有实物的模块也保留完整配置界面，只把状态标成「未检测到」。
const props = defineProps({
  devid: { type: String, required: true },
  // 设备本地页没有 relay 元数据库，行内的「调试」跳转只在管理台可用
  isLocal: { type: Boolean, default: false },
  isPhone: { type: Boolean, default: false },
  // 串口清单来自 sysinfo.serial / caps.allow_tty，父组件已经拿到，不再单独查
  serial: { type: Array, default: () => [] },
  allowTty: { type: Array, default: () => [] },
  initialPeri: { type: String, default: '' },
  // 名称/备注是管理台的元数据能力，数据与编辑弹窗都留在父组件，这里只管展示与触发
  canMeta: { type: Boolean, default: false },
  metaOf: { type: Function, default: () => () => null },
})
const emit = defineEmits(['peri', 'edit-meta'])

function labelOf(scope, key) {
  const m = props.metaOf(scope, key)
  return m && m.name ? m.name : String(key || '—')
}
function noteOf(scope, key) {
  const m = props.metaOf(scope, key)
  return m && m.note ? m.note : ''
}
function openMeta(scope, key, raw) {
  emit('edit-meta', scope, key, raw)
}

const router = useRouter()
const apiBase = computed(() => '/api/v1/agents/' + encodeURIComponent(props.devid) + '/sysop')

async function call(op, params, errRef) {
  errRef.value = ''
  try {
    const r = await Api.post(apiBase.value, { op, params: params || {} })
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
watch(peri, (v) => emit('peri', v))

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
  const m = props.metaOf('gpio', name)
  return (m && m.name) || ''
}

function lineLabel(l) {
  const m = props.metaOf('gpio', String(l.num))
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

// 分组是 lazy 页签，挂载即代表用户打开了外设页：这时才同时跑这几条只读命令
onMounted(() => { loadPeripherals() })
</script>

<style scoped>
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

/* GPIO 展开行 */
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
.i2c-addrs {
  display: flex;
  flex-wrap: wrap;
  gap: 4px;
}

@media (max-width: 760px) {
  .peri-form {
    max-width: 100%;
  }
  .peri-chip .peri-state {
    display: none;
  }
}
@media (max-width: 640px) {
  .gpio-lines {
    padding: 4px 4px 8px 4px;
  }
}
</style>

// 系统运维 tab：查询面板（info/limits/coredump/ip/ping/users/usb/rtc）、
// 条目名称/备注（relay 元数据）与非 root 时的控制项隐藏。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // 后端：op 白名单与参数校验
  const info = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'info', params: {} },
  })).json()
  h.check('sysop info 成功', info.ok === true && typeof info.data.root === 'boolean', info)
  const bad = await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'nope' },
  })
  h.check('未知 op 返回 400', bad.status() === 400)
  const badPid = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'limits', params: { pid: -3 } },
  })).json()
  h.check('非法 pid 被拒', badPid.ok === false)

  // 诊断白名单与参数边界
  const diagInfo = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'diag', params: { cmd: 'sysinfo' } },
  })).json()
  h.check('诊断概览返回主机信息',
    diagInfo.ok === true && diagInfo.data.cpu_count > 0 && !!diagInfo.data.kernel, diagInfo.error || '')
  const diagBad = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'diag', params: { cmd: 'nope' } },
  })).json()
  h.check('未知诊断项被拒', diagBad.ok === false && /不支持/.test(diagBad.error || ''), diagBad)
  const diagLines = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'diag', params: { cmd: 'dmesg', lines: 99999 } },
  })).json()
  h.check('诊断行数越界被拒', diagLines.ok === false, diagLines)

  // 网络配置与路由：非 root 时写操作给出可读原因
  const netCfg = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'net_config', params: {} },
  })).json()
  h.check('net_config 返回接口列表',
    netCfg.ok === true && Array.isArray(netCfg.data.interfaces) && !!netCfg.data.backend, netCfg.error || '')
  const netW = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'net_static', params: { ifname: 'lo', cidr: '10.0.0.1/24' } },
  })).json()
  h.check('非 root 改地址被拒且有原因', netW.ok === false && /root|不合法/.test(netW.error || ''), netW)
  const routeW = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'route_add', params: { dst: '10.99.0.0/16', dev: 'lo' } },
  })).json()
  h.check('非 root 加路由被拒且有原因', routeW.ok === false && /root|不合法/.test(routeW.error || ''), routeW)

  // 名称与备注：存 relay，不写设备
  const metaUrl = h.A + '/api/v1/agents/' + h.DEV + '/sysop/meta'
  const metaPut = await (await p.request.put(metaUrl, {
    data: { scope: 'ip', key: 'eth0', name: '上联口', note: '接核心交换机' },
  })).json()
  h.check('备注保存成功', metaPut.ok === true && metaPut.item && metaPut.item.name === '上联口', metaPut)
  const metaGet = await (await p.request.get(metaUrl)).json()
  h.check('备注可读取', (metaGet.items || []).some(
    (it) => it.scope === 'ip' && it.key === 'eth0' && it.note === '接核心交换机'), metaGet)
  const metaBad = await p.request.put(metaUrl, { data: { scope: 'nope', key: 'x', name: 'a' } })
  h.check('非法 scope 返回 400', metaBad.status() === 400)
  const metaClear = await (await p.request.put(metaUrl, {
    data: { scope: 'ip', key: 'eth0', name: '', note: '' },
  })).json()
  const metaAfter = await (await p.request.get(metaUrl)).json()
  h.check('清空后删除条目', metaClear.ok === true && metaClear.item === null &&
    !(metaAfter.items || []).some((it) => it.scope === 'ip' && it.key === 'eth0'), metaAfter)

  // 控制操作：测试 agent 非 root，应给出可读原因而不是崩
  const ctl = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'net_link', params: { ifname: 'lo', action: 'down' } },
  })).json()
  h.check('非 root 控制被拒且有原因', ctl.ok === false && /root|不合法/.test(ctl.error || ''), ctl)
  const ctlBad = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/sysop', {
    data: { op: 'net_link', params: { ifname: 'eth0', action: 'explode' } },
  })).json()
  h.check('非法 action 被拒', ctlBad.ok === false, ctlBad)

  await h.openDevice(p, '系统运维')
  await p.waitForSelector('.sysop', { timeout: 30000 })
  await p.waitForTimeout(1500)

  const sys = p.locator('.sysop')
  const inSysop = (name) => sys.getByRole('tab', { name })
  const txt = await sys.innerText()
  h.check('显示 agent 运行身份', /root|非 root/.test(txt), txt.slice(0, 120))

  // 默认落在「设备」分组；崩溃转储在「进程诊断」里
  await inSysop('进程诊断').click()
  await p.waitForTimeout(1200)
  h.check('崩溃转储已展示', (await sys.innerText()).includes('core_pattern'))

  // 资源限制
  // 系统诊断：概览 + 执行一条固定命令
  await inSysop('系统诊断').click()
  await p.waitForTimeout(1500)
  const sd = await sys.innerText()
  h.check('系统诊断显示概览', sd.includes('主机名') && sd.includes('根分区') && sd.includes('运行时长'), sd.slice(0, 200))
  await sys.locator('.w-diag').click()
  await p.waitForTimeout(300)
  await p.getByRole('option', { name: '磁盘占用（df -h）' }).click()
  await sys.getByRole('button', { name: '执行' }).click()
  await p.waitForTimeout(1500)
  const dfText = await sys.locator('.sysop-pre').first().innerText()
  h.check('诊断命令输出渲染', dfText.includes('/') && dfText.length > 20, dfText.slice(0, 80))

  await inSysop('资源限制').click()
  await p.waitForTimeout(1200)
  const lim = await sys.innerText()
  h.check('资源限制表有行', lim.includes('Max open files') && lim.includes('软限制'), lim.slice(0, 160))

  // 网络 + ping
  await inSysop('网络').click()
  await p.waitForTimeout(1200)
  const netRows = await sys.locator('.el-table__body tbody tr').count()
  h.check('IP 地址表有数据', netRows > 0, netRows)
  h.check('地址配置卡片可见', (await sys.innerText()).includes('地址配置'))
  const cfgCard = sys.locator('.sysop-card').filter({ hasText: '地址配置' }).first()
  h.check('地址配置列出接口', (await cfgCard.innerText()).includes('方式'))

  await sys.getByPlaceholder('IP / 主机名').fill('127.0.0.1')
  const [pingResp] = await Promise.all([
    p.waitForResponse((r) => r.url().includes('/sysop') && r.request().postData().includes('ping'), { timeout: 30000 }),
    sys.getByRole('button', { name: '测试' }).click(),
  ])
  const ping = await pingResp.json()
  h.check('ping 设备回环可达', ping.ok === true && ping.data.reachable === true, ping.error || '')
  h.check('ping 结果渲染', (await sys.innerText()).includes('可达'))

  // 用户
  await inSysop('用户').click()
  await p.waitForTimeout(1200)
  const users = await sys.innerText()
  h.check('用户列表含 root 与类型', users.includes('root') && users.includes('UID'), users.slice(0, 160))

  // 外设：概览 + 分组（串口 / GPIO / USB / 4G / Wi-Fi / 蓝牙 / I2C / SPI）
  await inSysop('外设').click()
  await p.waitForTimeout(1800)
  const inPeri = (name) => sys.locator('.peri-tabs .el-tabs__item', { hasText: name }).first()
  const ov = (await sys.locator('.peri-overview').innerText()).replace(/\n/g, ' | ')
  h.check('外设有硬件概览', ov.includes('硬件概览') && ov.includes('已检测'), ov)
  h.check('概览标出未检测的外设', ov.includes('未检测到'), ov)

  await inPeri('串口').click()
  await p.waitForTimeout(500)
  const sp = await sys.innerText()
  h.check('串口清单在外设页', sp.includes('/dev/pts') || sp.includes('允许打开'), sp.slice(0, 300))

  await inPeri('I2C').click()
  await p.waitForTimeout(700)
  const i2cText = await sys.innerText()
  h.check('I2C 面板', i2cText.includes('I2C') &&
    (i2cText.includes('总线') || i2cText.includes('没有 I2C')), i2cText.slice(0, 300))

  await inPeri('SPI').click()
  await p.waitForTimeout(700)
  const spiText = await sys.innerText()
  h.check('SPI 面板', spiText.includes('SPI') &&
    (spiText.includes('spidev') || spiText.includes('没有 spidev')), spiText.slice(0, 300))

  await inPeri('USB').click()
  await p.waitForTimeout(500)
  const usbText = await sys.innerText()
  h.check('USB 面板', usbText.includes('VID:PID') || usbText.includes('没有 USB'), usbText.slice(0, 300))

  await inPeri('4G').click()
  await p.waitForTimeout(500)
  const m4 = await sys.innerText()
  h.check('4G 面板有拨号配置', m4.includes('APN') && m4.includes('拨号'), m4.slice(0, 400))
  h.check('4G 无模块时说明原因',
    m4.includes('没有检测到 4G') || m4.includes('ModemManager'), m4.slice(0, 400))

  await inPeri('Wi-Fi').click()
  await p.waitForTimeout(500)
  const wifiText = await sys.innerText()
  h.check('Wi-Fi 面板有扫描与连接',
    wifiText.includes('SSID') && wifiText.includes('连接'), wifiText.slice(0, 400))

  await inPeri('蓝牙').click()
  await p.waitForTimeout(500)
  const bleText = await sys.innerText()
  h.check('蓝牙面板有适配器与扫描',
    bleText.includes('适配器') && bleText.includes('扫描'), bleText.slice(0, 400))

  await inPeri('GPIO').click()
  await p.waitForTimeout(500)
  h.check('GPIO 面板', (await sys.innerText()).includes('GPIO'))

  // GPIO：固定数据验证「芯片 → 引脚」两级与行内表单（宿主机没有 gpiochip）
  await p.route('**/api/v1/agents/*/sysop', async (route) => {
    const body = route.request().postData() || ''
    if (!body.includes('"gpio"')) return route.continue()
    if (body.includes('"chip"')) {
      return route.fulfill({
        contentType: 'application/json',
        body: JSON.stringify({
          ok: true, op: 'gpio',
          data: {
            chips: [], chip: 'gpiochip0',
            lines: [
              { num: 4, offset: 4, name: 'PA4', consumer: '', direction: 'in',
                active_low: false, drive: 'push-pull', busy: false, ours: false, value: null },
              { num: 6, offset: 6, name: 'LED', consumer: 'leds', direction: 'out',
                active_low: false, drive: 'push-pull', busy: true, ours: false, value: null },
            ],
          },
        }),
      })
    }
    return route.fulfill({
      contentType: 'application/json',
      body: JSON.stringify({
        ok: true, op: 'gpio',
        data: { chips: [{ name: 'gpiochip0', label: 'GPIOA', base: 0, ngpio: 16, held: 1 }], lines: [] },
      }),
    })
  })
  await sys.locator('.gpio-card').getByRole('button', { name: '刷新' }).click()
  await p.waitForTimeout(800)
  const chipRow = sys.locator('.gpio-chips .el-table__body-wrapper tbody tr').first()
  h.check('GPIO 芯片表有芯片', (await chipRow.innerText()).includes('gpiochip0'))
  await chipRow.dblclick()
  await p.waitForTimeout(1200)
  const gpioLines = sys.locator('.gpio-line-table .el-table__body-wrapper tbody tr')
  h.check('双击芯片展开引脚', await gpioLines.count() === 2, await gpioLines.count())
  const line1 = await gpioLines.nth(0).innerText()
  const line2 = await gpioLines.nth(1).innerText()
  h.check('引脚行显示编号与名称', line1.includes('4') && line1.includes('PA4'), line1)
  h.check('被占用引脚标注占用者', line2.includes('LED') && line2.includes('leds'), line2)
  h.check('行内有方向下拉', await gpioLines.nth(0).locator('.el-select').count() === 1)
  h.check('行内有电平开关', await gpioLines.nth(0).locator('.el-switch').count() >= 1)
  // 非 root：行内控件只读、无申请按钮
  h.check('非 root 方向下拉置灰', await gpioLines.nth(0).locator('.el-select input').first().isDisabled())
  h.check('非 root 无申请按钮', await sys.getByRole('button', { name: '申请' }).count() === 0)
  await p.unroute('**/api/v1/agents/*/sysop')

  // 名称/备注在界面上替换显示名
  await inSysop('网络').click()
  await p.waitForTimeout(1200)
  const aliasEdit = sys.locator('.sysop-edit').first()
  h.check('备注编辑按钮可见', await aliasEdit.count() > 0)
  await aliasEdit.click()
  await p.waitForTimeout(400)
  const dlg = p.locator('.el-dialog').filter({ hasText: '名称与备注' })
  await dlg.locator('input').first().fill('上联口')
  await dlg.getByRole('button', { name: '保存' }).click()
  await p.waitForTimeout(900)
  h.check('界面显示自定义名称', (await sys.innerText()).includes('上联口'))

  // 非 root：控制按钮不出现（测试 agent 以普通用户运行）
  const ctlBtn = sys.getByRole('button', { name: '控制' })
  h.check('非 root 不显示控制菜单', await ctlBtn.count() === 0)

  // 模拟 root 设备：验证 rlimit / core_pattern / 账号 / 防火墙 的结构化控制
  const SF = '|'
  await p.route('**/api/v1/agents/*/sysop', async (route) => {
    const body = JSON.parse(route.request().postData() || '{}')
    const op = body.op
    let data = {}
    if (op === 'info') {
      data = { root: true, priv: 'root', uid: 0, agent_pid: 1, kernel: '6.1.0', now: 0, tools: {} }
    } else if (op === 'limits') {
      data = { pid: 321, comm: 'sleeper', rows: [
        { item: 'Max open files', key: 'nofile', soft: '1024', hard: '4096', unit: 'files' },
      ] }
    } else if (op === 'coredump') {
      data = { pattern: 'core.%e.%p', uses_pid: '0', suid_dumpable: '0', systemd: false, files: [] }
    } else if (op === 'users') {
      data = { users: [
        { name: 'root', uid: 0, gid: 0, home: '/root', shell: '/bin/bash', system: false, locked: true, has_password: true },
        { name: 'alice', uid: 1000, gid: 1000, home: '/home/alice', shell: '/bin/bash', system: false, locked: false, has_password: true },
        { name: 'daemon', uid: 1, gid: 1, home: '/usr/sbin', shell: '/sbin/nologin', system: true, locked: true, has_password: false },
        { name: 'sync', uid: 4, gid: 65534, home: '/bin', shell: '/bin/sync', system: true, locked: false, has_password: false },
      ], sessions_text: '' }
    } else if (op === 'diag') {
      data = { cmd: 'df', title: 'df -h', exit_code: 0, text: 'Filesystem  Size Used Avail Use%\n/dev/root 7G 2G 5G 30% /' }
    } else if (op === 'net_config') {
      data = {
        backend: 'networkd', backend_name: 'systemd-networkd', persistent: true,
        config_dir: '/etc/systemd/network', note: '', nameservers: ['223.5.5.5'], default_routes: [],
        interfaces: [{
          ifname: 'eth0', state: 'up', mac: '00:11:22:33:44:55', addresses: ['192.168.1.20/24'],
          method: 'static', gateway: '192.168.1.1', dns: ['223.5.5.5'],
          source: '/etc/systemd/network/10-rtunnel-eth0.network', managed: true,
        }],
      }
    } else if (op === 'net_static' || op === 'net_dhcp') {
      data = { ifname: 'eth0', method: op === 'net_dhcp' ? 'dhcp' : 'static', rollback_sec: 120, persistent: true }
    } else if (op === 'firewall') {
      data = {
        backend: 'iptables', root: true, editable: true,
        chains: [{ id: 'ipt' + SF + 'filter' + SF + 'INPUT', table: 'filter', chain: 'INPUT', hint: 'policy ACCEPT' }],
        rules: [{ id: 'ipt' + SF + 'filter' + SF + 'INPUT' + SF + '-p tcp --dport 22 -j ACCEPT',
          chain: 'INPUT', spec: '-p tcp --dport 22 -j ACCEPT' }],
        sections: [{ title: 'iptables -S', text: '-P INPUT ACCEPT' }],
      }
    }
    await route.fulfill({ contentType: 'application/json', body: JSON.stringify({ ok: true, op, data }) })
  })
  await p.reload()
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '系统运维' }).click()
  await p.waitForSelector('.sysop', { timeout: 30000 })
  await p.waitForTimeout(1000)
  await sys.getByRole('tab', { name: '进程诊断' }).click()
  await p.waitForTimeout(1200)

  h.check('root 设备显示 core_pattern 修改入口', await sys.getByRole('button', { name: '修改' }).count() === 1)
  await sys.getByRole('button', { name: '修改' }).click()
  await p.waitForTimeout(400)
  const coreDlg = p.locator('.el-dialog').filter({ hasText: '崩溃转储设置' })
  h.check('core_pattern 弹窗带出当前值',
    await coreDlg.locator('input').nth(1).inputValue() === 'core.%e.%p')
  await coreDlg.getByRole('button', { name: '取消' }).click()
  await p.waitForTimeout(300)

  await inSysop('资源限制').click()
  await p.waitForTimeout(1200)
  const limRow = sys.locator('.limits-table .el-table__body-wrapper tbody tr').first()
  h.check('rlimit 行有调整按钮', await limRow.getByRole('button', { name: '调整' }).count() === 1)
  await limRow.getByRole('button', { name: '调整' }).click()
  await p.waitForTimeout(400)
  const rlDlg = p.locator('.el-dialog').filter({ hasText: '调整资源限制' })
  const rlTxt = await rlDlg.innerText()
  const rlSoft = await rlDlg.locator('input').nth(0).inputValue()
  const rlHard = await rlDlg.locator('input').nth(1).inputValue()
  h.check('rlimit 弹窗带出 pid 与限值',
    rlTxt.includes('321') && rlSoft === '1024' && rlHard === '4096', [rlTxt, rlSoft, rlHard])
  await rlDlg.getByRole('button', { name: '取消' }).click()
  await p.waitForTimeout(300)

  await inSysop('用户').click()
  await p.waitForTimeout(1200)
  const urows = sys.locator('.users-table .el-table__body-wrapper tbody tr')
  const rootRow = await urows.nth(0).innerText()
  const aliceRow = await urows.nth(1).innerText()
  h.check('用户行显示锁定状态', rootRow.includes('已锁定') && aliceRow.includes('正常'), [rootRow, aliceRow])
  h.check('root 行不给锁定按钮',
    await urows.nth(0).getByRole('button', { name: '锁定' }).count() === 0)
  h.check('普通账号可锁定', await urows.nth(1).getByRole('button', { name: '锁定' }).count() === 1)
  h.check('无密码账号不给解锁按钮',
    await urows.nth(2).getByRole('button', { name: '解锁' }).count() === 0)
  h.check('空密码账号标注无密码', (await urows.nth(3).innerText()).includes('无密码'))

  await inSysop('防火墙').click()
  await p.waitForTimeout(1500)
  h.check('防火墙结构化规则可见',
    (await sys.locator('.fw-spec').first().innerText()).includes('--dport 22'))
  h.check('防火墙有链选择与添加按钮',
    await sys.locator('.w-chain').count() === 1 &&
    await sys.getByRole('button', { name: '添加' }).count() === 1)
  h.check('防火墙规则可删除', await sys.getByRole('button', { name: '删除' }).count() === 1)

  // 地址配置：应用后出现回滚倒计时，点「保留」消失
  await inSysop('网络').click()
  await p.waitForTimeout(1400)
  const cfgRow = sys.locator('.el-table__body-wrapper tbody tr').filter({ hasText: 'eth0' }).first()
  h.check('地址配置显示静态地址与网关', (await cfgRow.innerText()).includes('192.168.1.20/24'))
  await cfgRow.getByRole('button', { name: '配置' }).click()
  await p.waitForTimeout(400)
  const netDlg = p.locator('.el-dialog').filter({ hasText: '静态地址' })
  const cidrInput = netDlg.locator('.el-form-item').filter({ hasText: '地址/前缀' }).locator('input')
  h.check('配置弹窗带出当前地址', (await cidrInput.inputValue()) === '192.168.1.20/24')
  await netDlg.getByRole('button', { name: '应用' }).click()
  await p.waitForTimeout(900)
  const banner = sys.locator('.apply-alert')
  h.check('应用后显示回滚倒计时', await banner.count() === 1 &&
    (await banner.innerText()).includes('自动回滚'), await banner.count())
  await banner.getByRole('button', { name: '保留此配置' }).click()
  await p.waitForTimeout(700)
  h.check('保留后倒计时消失', await sys.locator('.apply-alert').count() === 0)

  // 手机：不出现横向溢出
  await p.setViewportSize({ width: 390, height: 844 })
  await p.waitForTimeout(600)
  const overflow = await p.evaluate(() => document.documentElement.scrollWidth > document.documentElement.clientWidth + 2)
  h.check('390px 无横向溢出', !overflow)
  await h.shot(p, 'sysop-phone')

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

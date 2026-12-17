// 监控指标（sysinfo-metrics 插件）：采样配置、曲线与进程级指标
//   - 在插件页「监控」里打开曲线与采样配置
//   - 添加进程指标：进程候选表搜索、加入 CPU/内存
//   - 曲线下拉选择/取消只控制显示，不改采样；取消后数据仍在
//   - 采样配置行内停用/启用与修改参数立即写插件并生效
//   - 刷新后选择仍保留；两台设备之间不串指标
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1360, height: 1000 } })
  await h.login(p)

  async function pluginCall(devid, op, params, write) {
    const body = {
      op: write ? 'plugin_call_write' : 'plugin_call',
      params: { id: 'sysinfo-metrics', op, params: params || {} },
    }
    const r = await p.request.post(h.A + '/api/v1/agents/' + devid + '/plugin', { data: body })
    return r.json()
  }
  const openMonitor = async (devid) => {
    await p.goto(h.A + '/#/agents/' + devid + '?tab=plugins&plugin=sysinfo-metrics')
    await p.waitForSelector('.series-select', { timeout: 30000 })
    await p.waitForTimeout(1800)
  }
  const showGroup = async (label) => {
    await p.locator('.plg-cats .el-segmented__item', { hasText: label }).first().click()
    await p.waitForTimeout(1200)
  }
  const waitFor = async (fn, desc, timeout = 12000) => {
    const end = Date.now() + timeout
    let last
    while (Date.now() < end) {
      try {
        const v = await fn()
        if (v) return v
        last = v
      } catch (e) { last = String(e) }
      await p.waitForTimeout(350)
    }
    h.check(desc, false, last)
    return null
  }
  const cfgOf = async (devid) => {
    const r = await pluginCall(devid, 'series_config', {})
    return (r && r.data && r.data.items) || []
  }

  await openMonitor(h.DEV)
  h.check('监控已并入插件页',
    (await p.locator('.plg-plugins .el-tabs__item.is-active').innerText()).includes('监控'))
  h.check('图表已绘制', (await p.locator('.chart-box canvas').count()) > 0)
  let chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('默认选中系统指标 chip', chips.length > 0, chips)

  // ---- 添加进程指标：在采样配置的候选进程表里加入 CPU / 内存 ----
  await showGroup('采样配置')
  const procCard = p.locator('.plg-card')
    .filter({ has: p.locator('.plg-card-t', { hasText: '添加进程指标' }) }).first()
  // 附加候选表默认收起：先点标题栏的展开按钮
  await procCard.locator('.plg-card-h button', { hasText: '展开' }).click()
  await p.waitForTimeout(400)
  await procCard.locator('.plg-table tbody tr').first().waitFor({ timeout: 30000 })
  const q = procCard.locator('.plg-search input')
  await q.fill('rtunnel-agent')
  await q.press('Enter')
  await p.waitForTimeout(1000)
  const rows = procCard.locator('.plg-table tbody tr')
  h.check('按名字搜索到进程', (await rows.count()) >= 1, await rows.count())
  const first = rows.first()
  const pid = (await first.locator('td').first().innerText()).trim()
  const comm = (await first.locator('td').nth(1).innerText()).trim()
  h.check('搜到的是 agent 进程', comm === 'rtunnel-agent', comm)

  const cpuSeries = 'proc:' + pid + ':cpu'
  const memSeries = 'proc:' + pid + ':mem'
  await first.locator('button', { hasText: '加入 CPU' }).click()
  const addedCpu = await waitFor(async () => (await cfgOf(h.DEV)).some((x) => x.series === cpuSeries),
    '添加进程 CPU 已下发')
  h.check('进程 CPU 配置已生效', !!addedCpu)
  await p.waitForTimeout(1200)
  const rowAgain = procCard.locator('.plg-table tbody tr')
    .filter({ hasText: 'rtunnel-agent' }).first()
  await rowAgain.locator('button', { hasText: '加入内存' }).click()
  await waitFor(async () => (await cfgOf(h.DEV)).some((x) => x.series === memSeries), '添加进程内存已下发')
  await p.waitForTimeout(1500)

  const items0 = await cfgOf(h.DEV)
  const cfgCpu = items0.find((x) => x.series === cpuSeries)
  h.check('配置包含进程 CPU 指标', !!cfgCpu && cfgCpu.enabled === true, cfgCpu)
  h.check('配置包含进程内存指标', !!items0.find((x) => x.series === memSeries && x.enabled), items0.map((x) => x.series))

  // 采样点：带进程名、数值有效
  await p.waitForTimeout(3000)
  const ptsResp = await pluginCall(h.DEV, 'series_points', { series: cpuSeries, since_ts: 0 })
  const pts = (((ptsResp.data && ptsResp.data.items) || {})[cpuSeries] || {}).points || []
  h.check('进程 CPU 曲线有采样点', pts.length > 0, pts.length)
  h.check('采样点带进程名', pts.length > 0 && pts[pts.length - 1].name === comm, pts.slice(-1))
  h.check('采样点数值有效', pts.length > 0 && Number.isFinite(Number(pts[pts.length - 1].v)), pts.slice(-1))

  // 采样配置表显示友好名称（带进程名与 PID）
  const seriesCard = p.locator('.plg-card')
    .filter({ has: p.locator('.plg-card-t', { hasText: /^采样配置$/ }) }).first()
  await seriesCard.locator('.plg-card-h button', { hasText: '刷新' }).click()
  await p.waitForTimeout(1400)
  const tableText = await seriesCard.innerText()
  h.check('采样配置显示进程标签', tableText.includes('[' + pid + ']'), tableText.slice(0, 400))

  // ---- 曲线：进程指标出现在 chip 并绘制，刷新后选择保留 ----
  await showGroup('采样曲线')
  await p.waitForTimeout(1800)
  chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('chip 显示进程名和 PID', chips.some((t) => t.includes('[' + pid + ']')), chips)
  h.check('图表已绘制进程曲线', (await p.locator('.chart-box canvas').count()) > 0)
  // 选择器里再确认进程选项带名称
  await p.locator('.series-select .el-select__wrapper').click()
  await p.waitForTimeout(400)
  const ddOpts = await p.locator('.el-select-dropdown__item').allInnerTexts()
  h.check('指标下拉含进程选项', ddOpts.some((t) => t.includes('[' + pid + '] CPU')), ddOpts)
  await p.keyboard.press('Escape')

  await p.reload()
  await p.waitForSelector('.series-select', { timeout: 30000 })
  await p.waitForTimeout(1800)
  chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('刷新后仍选中进程', chips.some((t) => t.includes('[' + pid + ']')), chips)

  // 取消选择只隐藏曲线，不改设备采样（采样启停在配置里操作）
  const chip = p.locator('.series-select .el-tag', { hasText: '[' + pid + '] CPU' }).first()
  h.check('进程 CPU chip 存在', (await chip.count()) > 0)
  await chip.locator('.el-tag__close').click()
  await p.waitForTimeout(900)
  chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('取消后 chip 已移除', !chips.some((t) => t.includes('[' + pid + '] CPU')), chips)
  const cfgAfterHide = await pluginCall(h.DEV, 'series_config', {})
  h.check('取消曲线不改采样配置',
    ((cfgAfterHide.data && cfgAfterHide.data.items) || []).some((x) => x.series === cpuSeries && x.enabled === true))

  // ---- 采样配置行内停用 / 启用 ----
  await showGroup('采样配置')
  const procLabel = new RegExp('(\\[' + pid + '\\]|PID ' + pid + ')')
  const cfgRow = seriesCard.locator('.plg-table tbody tr', { hasText: procLabel })
    .filter({ hasText: 'CPU' }).first()
  await cfgRow.waitFor({ timeout: 20000 })
  await cfgRow.locator('button', { hasText: '停用' }).click()
  await waitFor(async () => {
    const row = (await cfgOf(h.DEV)).find((x) => x.series === cpuSeries)
    return !!row && row.enabled === false
  }, '停用指标已写入插件')
  await p.waitForTimeout(900)
  const cfgAfterOff = await pluginCall(h.DEV, 'series_config', {})
  const rowAfter = ((cfgAfterOff.data && cfgAfterOff.data.items) || []).find((x) => x.series === cpuSeries)
  h.check('配置里该进程指标已停用', !!rowAfter && rowAfter.enabled === false, rowAfter)
  const ptsAfterOff = await pluginCall(h.DEV, 'series_points', { series: cpuSeries, since_ts: 0 })
  const ptsOff = (((ptsAfterOff.data && ptsAfterOff.data.items) || {})[cpuSeries] || {}).points || []
  h.check('停用后释放采样缓存', ptsOff.length === 0, ptsOff.length)
  const memCfg = ((cfgAfterOff.data && cfgAfterOff.data.items) || []).find((x) => x.series === memSeries)
  h.check('只停了被停用的那一项', !!memCfg && memCfg.enabled === true, memCfg)

  const cfgRow2 = seriesCard.locator('.plg-table tbody tr', { hasText: procLabel })
    .filter({ hasText: 'CPU' }).first()
  await cfgRow2.locator('button', { hasText: '启用' }).click()
  await waitFor(async () => (await cfgOf(h.DEV)).some((x) => x.series === cpuSeries && x.enabled === true),
    '采样配置可重新启用')
  await p.waitForTimeout(600)

  // ---- 编辑采样参数（row_edit 弹窗） ----
  const editBtn = cfgRow2.locator('button', { hasText: '编辑' }).first()
  if ((await editBtn.count()) > 0) {
    await editBtn.click()
    const dlg = p.locator('.plg-row-edit-dlg')
    await dlg.waitFor({ timeout: 10000 })
    const numInput = dlg.locator('.el-input-number input').first()
    await numInput.fill('2')
    await numInput.blur()
    await dlg.locator('.el-dialog__footer button', { hasText: '保存' }).click()
    await waitFor(async () => {
      const row = (await cfgOf(h.DEV)).find((x) => x.series === cpuSeries)
      return !!row && Number(row.interval_sec) === 2
    }, '行编辑保存采样参数')
    await p.waitForTimeout(600)
    const cfg2 = await pluginCall(h.DEV, 'series_config', {})
    const row2 = ((cfg2.data && cfg2.data.items) || []).find((x) => x.series === cpuSeries)
    h.check('采样间隔已更新', !!row2 && Number(row2.interval_sec) === 2, row2)
  }

  // ---- 两台设备之间不串指标 ----
  await openMonitor(h.DEV2)
  chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('B 不显示 A 的进程 chip', !chips.some((t) => t.includes('[' + pid + ']')), chips)
  await p.locator('.series-select .el-select__wrapper').click()
  await p.waitForTimeout(500)
  const opts = await p.locator('.el-select-dropdown__item').allInnerTexts()
  h.check('B 的下拉不含 A 的进程', !opts.some((t) => t.includes('[' + pid + ']')), opts)
  const cfgB = await pluginCall(h.DEV2, 'series_config', {})
  const itemsB = (cfgB.data && cfgB.data.items) || []
  h.check('B 的配置只回 B 的指标', !itemsB.some((x) => String(x.series).startsWith('proc:')), itemsB.map((x) => x.series))

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await h.shot(p, 'metrics-device-b')
  await b.close()
  h.finish()
})()

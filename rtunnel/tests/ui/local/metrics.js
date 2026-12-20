// 设备本地页的监控指标（插件页）：默认选中进程 chip、可隐藏、采样配置只读。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1300, height: 950 } })
  const writes = []
  p.on('request', (r) => {
    if (r.method() === 'POST' && /\/plugin/.test(r.url())) {
      const body = r.postDataJSON() || {}
      if (body.op === 'plugin_call_write') writes.push(body)
    }
  })

  await p.goto(h.L + '/?token=' + h.LTOK + '#/device/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-metrics')
  await p.waitForSelector('.series-select', { timeout: 30000 })
  await p.waitForTimeout(3000)

  let chips = await p.locator('.series-select .el-tag').allInnerTexts()
  // 进程名要等采样点到达才显示，没到时是「PID 1 CPU」
  const isProc1 = (t) => /(\[1\]|PID 1)/.test(t)
  h.check('本地页默认显示进程 chip', chips.some(isProc1), chips)
  h.check('本地监控有曲线', (await p.locator('.chart-box canvas').count()) > 0)

  const procTag = p.locator('.series-select .el-tag', { hasText: /(\[1\]|PID 1)/ })
    .filter({ hasText: 'CPU' }).first()
  const close = procTag.locator('.el-tag__close')
  h.check('进程 chip 有关闭按钮', (await close.count()) === 1)
  await close.click()
  await p.waitForTimeout(900)
  chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('可以移除进程 chip', !chips.some((t) => isProc1(t) && /CPU/.test(t)), chips)
  h.check('本地页取消选择不写设备', writes.length === 0, writes)

  const tip = await p.locator('.series-tip').innerText().catch(() => '')
  h.check('本地页提示只读', tip.includes('本地页只读'), tip)

  // 采样配置分组：表格可见但所有写操作被禁用
  await p.locator('.plg-cats .el-segmented__item', { hasText: '采样配置' }).first().click()
  await p.waitForTimeout(1500)
  const cfgText = await p.locator('.plg-view').innerText()
  h.check('本地页标注采样只读', cfgText.includes('本地页只读'), cfgText.slice(0, 200))
  const btnStates = await p.locator('.plg-card .plg-table tbody tr button')
    .evaluateAll((els) => els.map((e) => ({ t: e.innerText.trim(), dis: e.disabled, cls: e.className, aria: e.getAttribute('aria-disabled') })))
  const bad = btnStates.filter((b) => !(b.dis || b.cls.includes('is-disabled') || b.aria === 'true'))
  h.check('本地页行内写操作禁用', btnStates.length > 0 && bad.length === 0, bad.slice(0, 8))
  h.check('本地页无启用编辑按钮',
    (await p.locator('.plg-row-edit-dlg').count()) === 0)

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 4))
  await b.close()
  h.finish()
})()

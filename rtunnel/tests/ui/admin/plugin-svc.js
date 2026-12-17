// 服务管理插件：左侧列表 + 右侧日志主从布局。只打开确认框后取消，不真的改系统服务。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-svc',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('#tab-sysop-svc').click()
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 20000 })
  await p.waitForTimeout(1200)

  const rows = await p.locator('.plg-card .plg-table tbody tr').count()
  h.check('服务列表有行', rows > 5, rows)
  const head = await p.locator('.plg-card .plg-table thead').first().innerText()
  h.check('服务表列有状态与开机项', /服务/.test(head) && /状态/.test(head) && /开机/.test(head), head)
  h.check('服务页左右主从布局', (await p.locator('.plg-cards.plg-has-side .region-side').count()) === 1, '')
  await h.shot(p, 'service-list')

  // 默认自动选中第一个服务，右侧日志卡显示当前服务
  const sel = p.locator('.plg-card .plg-table tbody tr.plg-row-sel').first()
  h.check('服务列表默认选中一行', (await sel.count()) > 0, '')
  const unit = (await sel.locator('td').first().innerText()).trim()
  const logCard = p.locator('.plg-card').filter({ hasText: '服务日志' }).first()
  await p.waitForTimeout(1200)
  h.check('日志卡显示当前服务名', (await logCard.innerText()).includes(unit), unit)

  // 点另一行，右侧日志参数随之切换
  const row2 = p.locator('.plg-card .plg-table tbody tr').nth(1)
  const unit2 = (await row2.locator('td').first().innerText()).trim()
  await row2.locator('td').first().click()
  await p.waitForTimeout(1200)
  h.check('切换服务行后日志卡跟随', (await logCard.innerText()).includes(unit2), unit2)

  // 日志区：测试环境无 root 辅助服务时显示错误原因；有输出则给等宽输出区
  const alert = (await logCard.locator('.el-alert__title').innerText().catch(() => '')).replace(/\s+/g, ' ')
  const out = (await logCard.locator('.plg-console-out').innerText().catch(() => '')).replace(/\s+/g, ' ')
  const receipt = (await logCard.locator('.plg-receipt').innerText().catch(() => '')).replace(/\s+/g, ' ')
  if (alert || receipt) {
    h.check('日志读不到时说明原因', /(root|辅助)/.test(alert + receipt), (alert + receipt).slice(0, 90))
  } else {
    h.check('日志结果有内容或说明', out.length > 0, out.slice(0, 80))
  }
  const cbtns = (await logCard.locator('button').allInnerTexts()).map((x) => x.trim())
  h.check('日志卡提供刷新/清空/复制', ['刷新', '清空', '复制'].every((x) => cbtns.includes(x)), cbtns)
  await logCard.scrollIntoViewIfNeeded()
  await h.shot(p, 'service-log')

  // 行内动作：点「重启」只验证确认框，取消后不应发请求
  const row = p.locator('.plg-card .plg-table tbody tr').filter({ has: p.locator('button', { hasText: '重启' }) }).first()
  h.check('行内提供重启入口', (await row.count()) > 0, '')
  if (await row.count()) {
    await row.locator('button', { hasText: '重启' }).first().click()
    await p.waitForSelector('.el-message-box', { timeout: 8000 })
    const box = (await p.locator('.el-message-box').innerText()).replace(/\s+/g, ' ')
    h.check('重启前有确认提示', /重启/.test(box), box.slice(0, 60))
    await h.shot(p, 'service-confirm')
    await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
    await p.waitForTimeout(300)
  }

  h.check('服务插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

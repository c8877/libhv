// 服务管理插件：列表、行内启停入口和日志跟随。只打开确认框后取消，不真的改系统服务。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-svc',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '服务管理' }).first().click()
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 20000 })
  await p.waitForTimeout(1000)

  const rows = await p.locator('.plg-card .plg-table tbody tr').count()
  h.check('服务列表有行', rows > 5, rows)
  const head = await p.locator('.plg-card .plg-table thead').first().innerText()
  h.check('服务表列有状态与开机项', /服务/.test(head) && /状态/.test(head) && /开机/.test(head), head)
  await h.shot(p, 'service-list')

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

  // 日志：默认选中第一个服务，点「查看」后结果内嵌；2 秒后跟随刷新不报错
  const logCard = p.locator('.plg-card').filter({ hasText: '日志' }).first()
  await logCard.locator('button', { hasText: '查看' }).first().click()
  await p.waitForTimeout(2500)
  const alert = (await logCard.locator('.el-alert__title').innerText().catch(() => '')).replace(/\s+/g, ' ')
  const receipt = (await logCard.locator('.plg-receipt').innerText().catch(() => '')).replace(/\s+/g, ' ')
  const out = (await logCard.locator('.plg-result').innerText().catch(() => '')).replace(/\s+/g, ' ')
  if (/root 辅助|root 权限/.test(alert + receipt)) {
    // 测试环境没起 rtunnel-agent-root；真机上日志由 helper 读取。
    // 失败原因只在回执里留一条（不再同时弹顶部 alert），这里要能看到它。
    h.check('日志读不到时回执说明原因', /root/.test(receipt) && /失败/.test(receipt), receipt.slice(0, 90))
  } else {
    h.check('日志结果有内容或说明', out.length > 20, out.slice(0, 80))
  }
  await logCard.scrollIntoViewIfNeeded()
  await h.shot(p, 'service-log')

  h.check('服务插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

// 进程插件：进程表与行内信号。只打开确认框后取消，不真的给进程发信号。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // 进程表现在只有一份，在「进程快照」里；「诊断与跟踪」只剩诊断与 strace
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-proc',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '进程快照' }).first().click()
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 20000 })
  await p.waitForTimeout(800)

  const rows = await p.locator('.plg-card .plg-table tbody tr').count()
  h.check('进程表有行', rows > 10, rows)
  const head = await p.locator('.plg-card .plg-table thead').first().innerText()
  h.check('进程表列有 pid/用户/状态/启动时间', /PID/.test(head) && /用户/.test(head) && /状态/.test(head) && /启动时间/.test(head), head)

  const row = p.locator('.plg-card .plg-table tbody tr').filter({ has: p.locator('button', { hasText: '结束' }) }).first()
  h.check('行内提供信号入口', (await row.count()) > 0, '')
  if (await row.count()) {
    await row.locator('button', { hasText: '结束' }).first().click()
    await p.waitForSelector('.el-message-box', { timeout: 8000 })
    const box = (await p.locator('.el-message-box').innerText()).replace(/\s+/g, ' ')
    h.check('发信号前有确认提示', /SIGTERM/.test(box), box.slice(0, 80))
    await h.shot(p, 'proc-signal-confirm')
    await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
    await p.waitForTimeout(300)
  }

  const form = p.locator('.plg-card').filter({ hasText: '自定义信号' }).first()
  await form.scrollIntoViewIfNeeded()
  h.check('自定义信号表单存在', (await form.locator('.el-form').count()) > 0, '')
  const sig = (await form.locator('.el-select__wrapper').first().innerText().catch(() => '')).trim()
  h.check('信号默认 TERM', /TERM/.test(sig), sig)
  await h.shot(p, 'proc-list')

  h.check('进程插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

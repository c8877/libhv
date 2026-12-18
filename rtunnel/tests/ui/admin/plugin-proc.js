// 进程插件：概览指标、进程表、行内信号与行详情抽屉、自定义信号抽屉。
// 只打开确认框后取消，不真的给进程发信号。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-proc',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('#tab-sysinfo-proc').click()
  await p.waitForSelector('.plg-card .el-descriptions', { timeout: 20000 })
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 20000 })
  await p.waitForTimeout(800)

  // 顶部概览：el-descriptions 展示进程总数/内存/负载
  const sumCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '系统负载' }) }).first()
  const stats = (await sumCard.locator('.el-descriptions').innerText()).replace(/\s+/g, ' ')
  h.check('顶部概览有进程数与负载', /进程总数/.test(stats) && /负载/.test(stats) && /内存/.test(stats), stats.slice(0, 140))
  h.check('内存有占比进度条', (await sumCard.locator('.el-progress').count()) > 0, '')

  const rows = await p.locator('.plg-card .plg-table tbody tr').count()
  h.check('进程表默认每页 10 行', rows > 0 && rows <= 10, rows)
  const pagerText = (await p.locator('.plg-card .plg-pager').innerText().catch(() => '')).replace(/\s+/g, ' ')
  const total = Number((pagerText.match(/共\s*(\d+)\s*条/) || [])[1] || 0)
  h.check('进程表超过 10 行时出现分页', total > 10, pagerText)
  const noInnerScroll = await p.locator('.plg-card .plg-table').first().evaluate((el) => {
    const wrap = el.querySelector('.el-table__body-wrapper')
    return !!wrap && wrap.scrollHeight <= wrap.clientHeight + 2
  })
  h.check('进程表表格不内部滚动', noInnerScroll, '')
  const head = await p.locator('.plg-card .plg-table thead').first().innerText()
  h.check('进程表列有 pid/用户/状态/启动时间', /PID/.test(head) && /用户/.test(head) && /状态/.test(head) && /启动时间/.test(head), head)

  // 点行进详情抽屉：不再需要手输 PID
  const firstRow = p.locator('.plg-card .plg-table tbody tr').first()
  const pidText = (await firstRow.locator('td').first().innerText()).trim()
  await firstRow.locator('td').first().click()
  await p.waitForSelector('.plg-detail-drawer', { timeout: 8000 })
  await p.waitForTimeout(900)
  const detailText = (await p.locator('.plg-detail-drawer').innerText()).replace(/\s+/g, ' ')
  h.check('行点击打开进程详情抽屉', /PID/.test(detailText) && /命令行/.test(detailText) && /工作目录/.test(detailText), detailText.slice(0, 140))
  h.check('详情抽屉包含选中进程 PID', detailText.includes(pidText), { pidText, detail: detailText.slice(0, 80) })
  await p.keyboard.press('Escape')
  await p.waitForTimeout(500)

  // 行选中后出现上下文宫格：自定义信号抽屉入口可用，点开信号默认 TERM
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
  // 选中一行再打开信号抽屉
  await firstRow.locator('td').first().click()
  await p.waitForTimeout(800)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(400)
  const sigTrigger = p.locator('.plg-drawer-entry button', { hasText: '发送自定义信号' }).first()
  h.check('自定义信号改为行选中后的抽屉入口', (await sigTrigger.count()) > 0 && !(await sigTrigger.isDisabled()), '')
  if (await sigTrigger.count()) {
    await sigTrigger.click()
    await p.waitForSelector('.plg-form-drawer', { timeout: 8000 })
    await p.waitForTimeout(500)
    const sig = (await p.locator('.plg-form-drawer .el-select__wrapper').first().innerText().catch(() => '')).trim()
    h.check('信号默认 TERM', /TERM/.test(sig), sig)
    const pidVal = await p.locator('.plg-form-drawer input').first().inputValue()
    h.check('PID 预填为选中进程', pidVal === pidText, { pidVal, pidText })
    await p.keyboard.press('Escape')
  }
  await h.shot(p, 'proc-list')

  h.check('进程插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

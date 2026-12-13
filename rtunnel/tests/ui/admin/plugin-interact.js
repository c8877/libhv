// 插件页交互巡检：排序、分页、表单提交、结果区、目录树钻取、服务筛选。
// 这些是「看起来对但点下去没反应」的高发区，卡片渲染用例覆盖不到。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  const open = async (id) => {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=' + id, { waitUntil: 'domcontentloaded' })
    await p.waitForTimeout(2500)
  }

  // ---- 1. 表格排序：点表头后箭头与首行都要变 ----
  await open('sysop-svc')
  // 按「有状态筛选条」定位服务表：卡片说明里也含“服务名”，按文本过滤会命中日志卡
  const card = p.locator('.plg-card').filter({ has: p.locator('.plg-facet') }).first()
  await card.locator('.plg-table tbody tr').first().waitFor({ timeout: 30000 })
  const firstUnit = async () => (await card.locator('.plg-table tbody tr').first().locator('td').first().innerText()).trim()
  const u1 = await firstUnit()
  const head = card.locator('.plg-table th', { hasText: '服务' }).first()
  await head.locator('.cell').click()
  await p.waitForTimeout(600)
  const cls1 = (await head.getAttribute('class')) || ''
  h.check('服务表点表头出现升序箭头', cls1.includes('ascending'), cls1)
  await head.locator('.cell').click()
  await p.waitForTimeout(600)
  h.check('服务表再点变降序', ((await head.getAttribute('class')) || '').includes('descending'), '')
  const u3 = await firstUnit()
  h.check('降序后首行与升序不同', u1 !== u3, [u1, u3])

  // ---- 2. 状态筛选：只看运行中，行内「停止」按钮不该出现在失败行 ----
  await card.locator('.plg-facet', { hasText: '运行' }).locator('label', { hasText: '运行中' }).click()
  await p.waitForTimeout(600)
  const states = (await card.locator('.plg-table tbody tr td:nth-child(2)').allInnerTexts()).map((x) => x.trim())
  h.check('运行中筛选生效', states.length > 0 && states.every((x) => x === '运行中'), states.slice(0, 4))
  const btns = (await card.locator('.plg-table tbody tr').first().locator('button').allInnerTexts()).map((x) => x.trim())
  h.check('运行中的行给停止不给启动', btns.includes('停止') && !btns.includes('启动'), btns)
  await h.shot(p, 'svc-filter')

  // ---- 3. 关键字筛选 ----
  await card.locator('.plg-facet', { hasText: '运行' }).locator('label', { hasText: '全部' }).click()
  await p.waitForTimeout(400)
  await card.locator('.plg-search input').fill('cron')
  await p.waitForTimeout(700)
  const cron = (await card.locator('.plg-table tbody tr td:first-child').allInnerTexts()).map((x) => x.trim())
  h.check('服务名关键字过滤', cron.length > 0 && cron.every((x) => x.includes('cron')), cron.slice(0, 4))
  await card.locator('.plg-search input').fill('')
  await p.waitForTimeout(600)

  // ---- 4. 分页 ----
  const pager = card.locator('.plg-pager .el-pagination')
  const total = Number((await card.locator('.plg-pager').innerText()).replace(/[^\d]/g, '').slice(0, 4)) || 0
  if (total > 15) {
    await pager.locator('.btn-next').click()
    await p.waitForTimeout(600)
    h.check('服务表翻页到第 2 页', ((await pager.locator('.el-pager li.is-active').innerText()) || '').trim() === '2', '')
  } else {
    h.skip('服务表翻页到第 2 页', '服务数量不足一页')
  }

  // ---- 5. 表单提交 + 结果区（诊断 uptime）----
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '诊断与跟踪' }).first().click()
  await p.waitForTimeout(1500)
  // 诊断只剩一个分组，页面不再显示分组胶囊
  const diagCat = p.locator('.plg-cats .el-check-tag', { hasText: '诊断' }).first()
  if (await diagCat.count()) await diagCat.click()
  await p.waitForTimeout(1200)
  const diag = p.locator('.plg-card').filter({ hasText: '执行诊断' }).first()
  await diag.locator('.el-select').click()
  await p.waitForTimeout(300)
  const opt = p.locator('.el-select-dropdown__item:visible').filter({ hasText: 'uptime' }).first()
  if (await opt.count()) {
    await opt.click()
    await diag.locator('button', { hasText: '执行' }).click()
    await p.waitForSelector('.plg-result .plg-pre', { timeout: 25000 })
    const out = (await diag.locator('.plg-result .plg-pre').innerText()).replace(/\s+/g, ' ')
    h.check('诊断结果有 uptime 输出', /load average|up\s/i.test(out), out.slice(0, 70))
    await h.shot(p, 'diag-result')
    const btns2 = (await diag.locator('.plg-result button').allInnerTexts()).map((x) => x.trim())
    h.check('结果区有复制按钮', btns2.includes('复制'), btns2)
  } else {
    h.skip('诊断结果有 uptime 输出', '诊断项里没有 uptime')
  }

  // ---- 6. 目录树：选挂载点 → 开始扫描 → 进子目录 → 上一级 ----
  await open('sysinfo-storage')
  // 说明卡正文里也有「开始扫描」，必须按工具栏元素定位
  const tree = p.locator('.plg-card').filter({ has: p.locator('.plg-tree-bar') }).first()
  await tree.locator('.plg-filter').click()
  await p.waitForTimeout(400)
  await p.locator('.el-select-dropdown__item:visible').first().click()
  await p.waitForTimeout(300)
  await tree.locator('button', { hasText: '开始扫描' }).click()
  // 等树卡片自己的行：页面上还有挂载点表，用全局等待会立刻命中别人的行
  await p.waitForFunction(() => {
    const t = [...document.querySelectorAll('.plg-card')].find((x) => x.querySelector('.plg-tree-bar'))
    return t && t.querySelectorAll('.plg-table tbody tr').length > 0
  }, null, { timeout: 90000 }).catch(() => {})
  const trows = await tree.locator('.plg-table tbody tr').count()
  const tstate = (await tree.locator('.plg-tree-bar').innerText()).replace(/\s+/g, ' ')
  h.check('目录扫描出条目', trows > 0, { trows, tstate })
  const dirRow = tree.locator('.plg-table tbody tr').filter({ hasText: '目录' }).first()
  if (await dirRow.count()) {
    const name = (await dirRow.locator('td').first().innerText()).trim()
    await dirRow.locator('td').first().click()
    await p.waitForTimeout(4000)
    const path = await tree.locator('.plg-tree-path').innerText()
    h.check('点目录进入下一层', path.includes(name), path)
    await tree.locator('button', { hasText: '上一级' }).click()
    await p.waitForTimeout(3000)
    h.check('上一级回到挂载点根', !(await tree.locator('.plg-tree-path').innerText()).includes(name), '')
    await h.shot(p, 'tree-drill')
  } else {
    h.skip('点目录进入下一层', '这一层没有子目录')
  }

  // ---- 7. 串口：连接 / 断开按钮状态 ----
  await open('sysop-dev')
  await p.locator('.plg-cats .el-check-tag', { hasText: '串口' }).first().click()
  await p.waitForTimeout(1500)
  const ser = p.locator('.plg-card').filter({ hasText: '串口控制台' }).first()
  const sendBtn = ser.locator('button', { hasText: '发送' }).first()
  h.check('未连接时发送按钮禁用', await sendBtn.isDisabled(), '')
  await ser.locator('button', { hasText: '连接' }).click()
  await p.waitForSelector('.plg-card .el-tag', { timeout: 15000 })
  await p.waitForTimeout(2500)
  const stText = (await ser.innerText()).replace(/\s+/g, ' ')
  h.check('连接后状态变为已连接', /已连接/.test(stText), stText.slice(0, 80))
  await ser.locator('button', { hasText: '断开' }).click()
  await p.waitForTimeout(1200)
  h.check('断开后状态回到未连接', /未连接/.test((await ser.innerText()).replace(/\s+/g, ' ')), '')
  await h.shot(p, 'serial-toggle')

  console.log('ERRS', errs.length, errs.slice(0, 4))
  await b.close()
  h.finish()
})().catch((e) => { console.error('THROW', e.message); process.exit(1) })

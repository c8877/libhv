// 插件串口控制台：走 /ws/plugin 通道打开测试 PTY，验证连接/断开与只读降级。
// 测试机没有真实串口板，run-ui.sh 会把两个 PTY 的路径放进 TTY1/TTY2。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-dev',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '外设' }).first().click()
  await p.locator('.plg-cats .el-segmented__item', { hasText: '串口' }).first().click()
  await p.waitForTimeout(1200)

  const card = p.locator('.plg-card').filter({ hasText: '串口控制台' }).first()
  h.check('串口卡片已渲染', (await card.count()) > 0, '')

  // 选择测试 PTY（选项标签是 pts/N，值是完整路径）
  const tty = (process.env.TTY1 || '').split('/').pop()
  const sel = card.locator('.plg-filter').first()
  if (tty) {
    await sel.click()
    await p.waitForTimeout(300)
    // 必须带 pts/ 前缀：只按 "3" 匹配会选中 pts/13 这类别的终端
    const opt = p.locator('.el-select-dropdown__item:visible').filter({ hasText: 'pts/' + tty }).first()
    h.check('串口下拉包含测试端口', (await opt.count()) > 0, 'pts/' + tty)
    if (await opt.count()) {
      await opt.click()
      await p.waitForTimeout(600)
    }
  }

  await card.locator('button', { hasText: '连接' }).first().click()
  await p.waitForTimeout(2500)
  const text = (await card.innerText()).replace(/\s+/g, ' ')
  const alert = await card.locator('.el-alert__title').innerText().catch(() => '')
  h.check('连接后显示已连接或明确错误', /已连接/.test(text) || alert.length > 0, text.slice(0, 100) + ' ' + alert)
  await h.shot(p, 'serial-connected')

  if (/已连接/.test(text)) {
    // 测试 PTY 的 master 侧做了回环：发出去的内容应该原样回来
    const input = card.locator('.plg-stream-in input').first()
    await input.fill('plugin-serial-ping')
    await input.press('Enter')
    await p.waitForTimeout(2000)
    const out = (await card.locator('.plg-stream-out').innerText()).replace(/\s+/g, ' ')
    h.check('串口收发回环成功', /plugin-serial-ping/.test(out), out.slice(0, 120))
    await h.shot(p, 'serial-echo')

    // 只读模式下的连接不发送写数据，这里只验证断开按钮回位
    await card.locator('button', { hasText: '断开' }).first().click()
    await p.waitForTimeout(800)
    const after = (await card.innerText()).replace(/\s+/g, ' ')
    h.check('断开后回到未连接', /未连接/.test(after), after.slice(0, 80))
  }

  // ---- 串口配置：保存、列表展示、控制台选项带别名、删除 ----
  const cfgCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: /^串口配置$/ }) }).first()
  const formCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '添加或修改串口配置' }) }).first()
  h.check('串口配置表与抽屉入口已渲染',
    (await cfgCard.count()) === 1 && (await formCard.count()) === 1 &&
    (await formCard.locator('.plg-drawer-entry button').count()) === 1, '')
  if (tty && (await formCard.count()) === 1) {
    await formCard.locator('.plg-drawer-entry button').first().click()
    await p.waitForSelector('.plg-form-drawer:visible', { timeout: 8000 })
    const drawer = p.locator('.plg-form-drawer:visible')
    const pathSel = drawer.locator('.el-form-item').first().locator('.el-select')
    await pathSel.click()
    await p.waitForTimeout(300)
    const cfgOpt = p.locator('.el-select-dropdown__item:visible').filter({ hasText: 'pts/' + tty }).first()
    if (await cfgOpt.count()) await cfgOpt.click()
    else await p.keyboard.press('Escape')
    await drawer.locator('.el-form-item').filter({ hasText: '别名' }).locator('input').fill('unit-tty')
    await drawer.locator('button', { hasText: '保存' }).click()
    await p.waitForSelector('.plg-form-drawer:visible .plg-result .plg-pre', { timeout: 15000 })
    const res = (await drawer.locator('.plg-result .plg-pre').innerText()).replace(/\s+/g, ' ')
    h.check('串口配置保存成功', res.includes('已保存') && res.includes('unit-tty'), res.slice(0, 120))
    await p.waitForTimeout(600)
    const row = cfgCard.locator('.plg-table tbody tr').filter({ hasText: 'unit-tty' }).first()
    h.check('串口配置列表出现新行', (await row.count()) > 0 &&
      (await row.innerText()).includes('pts/' + tty), await row.innerText().catch(() => ''))
    // 保存后抽屉保留结果，关闭后再继续操作配置表
    await p.keyboard.press('Escape')
    await p.waitForTimeout(500)
    // 控制台端口选项显示别名
    await card.locator('.plg-filter').click()
    await p.waitForTimeout(300)
    const optTexts = await p.locator('.el-select-dropdown__item:visible').allInnerTexts()
    h.check('控制台端口选项显示别名', optTexts.some((x) => x.includes('unit-tty')), optTexts.slice(0, 6))
    await p.keyboard.press('Escape')
    // 删除配置（确认框）
    await row.locator('button', { hasText: '删除' }).click()
    await p.waitForSelector('.el-message-box', { timeout: 8000 })
    await p.locator('.el-message-box__btns button', { hasText: '确定' }).click()
    await p.waitForTimeout(800)
    const afterDel = await cfgCard.locator('.plg-table tbody tr').filter({ hasText: 'unit-tty' }).count()
    h.check('串口配置删除后行消失', afterDel === 0, afterDel)
  }

  // 强制接管连接前必须二次确认，取消后保持未连接
  const pickMode = async (page, c, label) => {
    await c.locator('.plg-stream-bar .el-select').first().click()
    await page.waitForTimeout(300)
    await page.locator('.el-select-dropdown__item:visible').filter({ hasText: label }).first().click()
    await page.waitForTimeout(300)
  }
  if (await card.count()) {
    await pickMode(p, card, '强制接管')
    await card.locator('button', { hasText: '连接' }).first().click()
    await p.waitForSelector('.el-message-box', { timeout: 8000 })
    const confirmText = await p.locator('.el-message-box').innerText()
    h.check('强制接管连接前有确认', /强制接管/.test(confirmText), confirmText.slice(0, 80))
    await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
    await p.waitForTimeout(500)
    h.check('取消后串口仍未连接', /未连接/.test((await card.innerText()).replace(/\s+/g, ' ')), '')
  }

  // 双页面：只读监听挂到现有 owner 上、强制接管替换现有会话
  if (tty && (await card.count())) {
    const p2res = await h.openPage(b)
    const p2 = p2res.page
    await h.login(p2)
    await p2.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-dev&group=serial',
      { waitUntil: 'domcontentloaded' })
    await p2.waitForSelector('.plg-card', { timeout: 30000 })
    const card2 = p2.locator('.plg-card').filter({ hasText: '串口控制台' }).first()
    await card2.waitFor({ state: 'visible', timeout: 15000 })
    // 等串口列表首次推送完成（auto_first 会填上筛选值）再展开下拉
    await p2.waitForTimeout(2500)
    await card2.locator('.plg-filter').first().click()
    await p2.waitForSelector('.el-select-dropdown__item:visible', { timeout: 15000 })
    const opt2 = p2.locator('.el-select-dropdown__item:visible').filter({ hasText: 'pts/' + tty }).first()
    h.check('第二页端口下拉有测试端口', (await opt2.count()) > 0, '')
    if (await opt2.count()) await opt2.click()
    await p2.waitForTimeout(500)

    // 没有 owner 时只读监听应明确报错
    await pickMode(p2, card2, '只读监听')
    await card2.locator('button', { hasText: '连接' }).first().click()
    await p2.waitForFunction(() => {
      const c = [...document.querySelectorAll('.plg-card')].find((x) => x.textContent.includes('串口控制台'))
      return c && /tty not open|未打开|失败/.test(c.textContent)
    }, null, { timeout: 10000 }).catch(() => {})
    const noOwner = (await card2.innerText()).replace(/\s+/g, ' ')
    h.check('没有读写会话时只读监听报错', /tty not open/.test(noOwner), noOwner.slice(0, 120))

    // p1 正常打开 owner，p2 再开只读监听，能看到 p1 发出的数据
    await pickMode(p, card, '读写')
    await card.locator('button', { hasText: '连接' }).first().click()
    await p.waitForFunction(() => {
      const c = [...document.querySelectorAll('.plg-card')].find((x) => x.textContent.includes('串口控制台'))
      return c && /已连接/.test(c.textContent)
    }, null, { timeout: 15000 })
    await pickMode(p2, card2, '只读监听')
    await card2.locator('button', { hasText: '连接' }).first().click()
    await p2.waitForFunction(() => {
      const c = [...document.querySelectorAll('.plg-card')].find((x) => x.textContent.includes('串口控制台'))
      return c && /已连接/.test(c.textContent)
    }, null, { timeout: 15000 })
    const monInput = card2.locator('.plg-stream-in input').first()
    h.check('只读监听输入框禁用', await monInput.isDisabled(), '')
    await card.locator('.plg-stream-in input').first().fill('monitor-ping')
    await card.locator('.plg-stream-in input').first().press('Enter')
    await p2.waitForTimeout(1500)
    const monOut = (await card2.locator('.plg-stream-out').innerText()).replace(/\s+/g, ' ')
    h.check('只读监听收到 owner 的收发数据', /monitor-ping/.test(monOut), monOut.slice(0, 120))

    // p2 断开监听后改成强制接管：确认后 p1 被断开，p2 成为新 owner
    await card2.locator('button', { hasText: '断开' }).first().click()
    await p2.waitForTimeout(700)
    await pickMode(p2, card2, '强制接管')
    await card2.locator('button', { hasText: '连接' }).first().click()
    await p2.waitForSelector('.el-message-box', { timeout: 8000 })
    await p2.locator('.el-message-box__btns button', { hasText: '确定' }).click()
    await p2.waitForTimeout(1500)
    h.check('强制接管后新会话已连接',
      /已连接/.test((await card2.innerText()).replace(/\s+/g, ' ')), '')
    h.check('强制接管后原会话被断开',
      /未连接/.test((await card.innerText()).replace(/\s+/g, ' ')),
      (await card.innerText()).replace(/\s+/g, ' ').slice(0, 100))
    await p2res.ctx.close()
  }

  h.check('串口控制无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

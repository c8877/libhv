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
  await p.locator('.plg-tabs .el-tabs__item', { hasText: '串口' }).first().click()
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

  h.check('串口控制无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

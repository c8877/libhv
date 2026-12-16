// 可访问性与主题：键盘操作、ARIA 名称、空态 CTA、图表色变量
//
// 不引入 axe（离线环境没装），用真实键盘事件和可访问名称断言覆盖关键路径。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { ctx, page, errs } = await h.openPage(b)
  await h.login(page)

  // ---------------------------------------------------------------- 跳转链接
  await page.goto(h.A + '/#/agents')
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 30000 })
  await page.evaluate(() => { document.body.setAttribute('tabindex', '-1'); document.body.focus() })
  await page.keyboard.press('Tab')
  const first = await page.evaluate(() => ({
    cls: String((document.activeElement || {}).className || ''),
    text: String((document.activeElement || {}).innerText || ''),
  }))
  h.check('首个 Tab 停在「跳到主内容」', first.cls.includes('skip') && first.text.includes('跳到主内容'), first)
  await page.keyboard.press('Enter')
  const focusedMain = await page.evaluate(() => (document.activeElement || {}).id)
  h.check('跳转后焦点在主内容', focusedMain === 'main', focusedMain)
  h.check('跳转没有改坏 hash 路由', page.url().includes('/#/agents'), page.url())

  // ---------------------------------------------------------------- 主题控件
  await page.locator('button[aria-label="主题"]').click()
  await page.waitForSelector('.swatches .swatch', { timeout: 5000 })
  const swatches = page.locator('.swatches .swatch')
  const n = await swatches.count()
  h.check('主题色是真实按钮', n === 7, n)
  const labels = await swatches.evaluateAll((els) => els.map((e) => e.getAttribute('aria-label') || ''))
  h.check('每个色块都有可读名称', labels.every((x) => x.startsWith('主题色 #')), labels)
  await page.waitForTimeout(400)
  await h.shot(page, 'a11y-theme')

  const lightCpu = await page.evaluate(() =>
    getComputedStyle(document.documentElement).getPropertyValue('--chart-cpu').trim())
  await page.locator('.theme-modes button', { hasText: '深色' }).click()
  await page.waitForTimeout(600)
  const darkCpu = await page.evaluate(() =>
    getComputedStyle(document.documentElement).getPropertyValue('--chart-cpu').trim())
  h.check('深色切换后图表变量跟着变', lightCpu === '#4a9eff' && darkCpu === '#6cb2ff',
    { lightCpu, darkCpu })
  h.check('深色类已挂到 html', await page.evaluate(() => document.documentElement.classList.contains('dark')))

  // 深色下看监控页的曲线是否还读得清
  await page.goto(h.A + '/#/agents/uitest?tab=plugins&plugin=sysinfo-metrics')
  await page.waitForSelector('.chart-box canvas', { timeout: 30000 })
  await page.waitForTimeout(2200)
  h.check('深色下曲线仍在渲染', (await page.locator('.chart-box canvas').count()) > 0)
  await h.shot(page, 'a11y-dark-charts')

  // 恢复浅色，后面的截图保持默认观感
  await page.goto(h.A + '/#/agents')
  await page.locator('button[aria-label="主题"]').click()
  await page.locator('.theme-modes button', { hasText: '浅色' }).click()
  await page.waitForTimeout(400)

  // ---------------------------------------------------------------- 设备表格键盘
  await page.goto(h.A + '/#/agents')
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  await page.locator('.table-wrap').focus()
  await page.keyboard.press('ArrowDown')
  await page.waitForTimeout(200)
  h.check('方向键选中当前行', (await page.locator('.el-table__body tr.current-row').count()) === 1,
    await page.locator('.el-table__body tr.current-row').count())
  await page.keyboard.press('Enter')
  await page.waitForURL(/\/agents\/[^/?#]+/, { timeout: 8000 })
  h.check('回车打开设备详情', /\/agents\/uitest/.test(page.url()), page.url())

  // ---------------------------------------------------------------- 右键菜单键盘
  await page.goto(h.A + '/#/agents')
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  await page.locator('.table-wrap').focus()
  await page.keyboard.press('ArrowDown')
  await page.keyboard.press('Shift+F10')
  await page.waitForSelector('.ctx-menu', { timeout: 5000 })
  const focusedItem = await page.evaluate(() => {
    const el = document.activeElement
    return el ? { cls: el.className, text: el.innerText } : null
  })
  h.check('菜单打开后焦点在第一项', !!(focusedItem && focusedItem.cls.includes('ctx-item')), focusedItem)
  await page.keyboard.press('ArrowDown')
  const moved = await page.evaluate(() => String((document.activeElement || {}).innerText || '').trim())
  h.check('方向键在菜单项之间移动', moved.length > 0 && moved !== focusedItem.text.trim(), moved)
  await page.keyboard.press('Escape')
  await page.waitForTimeout(200)
  h.check('Esc 关闭菜单', (await page.locator('.ctx-menu').count()) === 0)
  const back = await page.evaluate(() => String((document.activeElement || {}).className || ''))
  h.check('Esc 后焦点回到表格', back.includes('table-wrap'), back)
  await page.waitForTimeout(500)
  await h.shot(page, 'a11y-keyboard')

  // ---------------------------------------------------------------- 空态 CTA
  await page.goto(h.A + '/#/tasks')
  await page.waitForSelector('.el-table', { timeout: 20000 })
  await page.waitForTimeout(600)
  // 前面的用例可能已经建过任务：只有空表时才检查初始空态
  const taskRows = await page.locator('.el-table__body tbody tr').count()
  if (!taskRows) {
    const t = await page.locator('.el-table__empty-block').innerText()
    h.check('任务空态给下一步', t.includes('分发文件') || t.includes('清除筛选'), t)
  }

  await page.locator('.search input').fill('zzz-no-such-task')
  await page.waitForSelector('.el-table__empty-block', { timeout: 8000 })
  const taskEmpty = page.locator('.el-table__empty-block')
  h.check('筛选后空态给「清除筛选」', (await taskEmpty.innerText()).includes('清除筛选'),
    await taskEmpty.innerText())
  await taskEmpty.locator('button', { hasText: '清除筛选' }).click()
  await page.waitForTimeout(700)
  h.check('清除筛选后搜索框已空', (await page.locator('.search input').inputValue()) === '')

  await page.goto(h.A + '/#/audit')
  await page.waitForSelector('.el-table', { timeout: 20000 })
  await page.waitForTimeout(600)
  await page.locator('.w220 input').fill('zzz-no-such-audit')
  await page.waitForTimeout(500)
  const auditEmpty = page.locator('.el-table__empty-block')
  h.check('审计空态可清除筛选', (await auditEmpty.innerText()).includes('清除筛选'),
    await auditEmpty.innerText())
  await auditEmpty.locator('button', { hasText: '清除筛选' }).click()
  await page.waitForTimeout(400)
  h.check('清除后审计记录回来', (await page.locator('.el-table__body tbody tr').count()) > 0,
    await page.locator('.el-table__body tbody tr').count())

  // ---------------------------------------------------------------- 插件表格键盘
  // 插件卡片是数据面最常用的界面：表格要能聚焦、能用方向键选行、能读出快捷键。
  await page.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-svc',
    { waitUntil: 'domcontentloaded' })
  await page.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 30000 })
  await page.waitForTimeout(1200)
  const grid = page.locator('.plg-table-wrap.plg-kb').first()
  h.check('插件表格可聚焦', (await grid.getAttribute('tabindex')) === '0', await grid.getAttribute('tabindex'))
  h.check('插件表格声明 grid 与快捷键',
    (await grid.getAttribute('role')) === 'grid' &&
    (await grid.getAttribute('aria-keyshortcuts') || '').includes('Shift+F10') &&
    (await grid.getAttribute('aria-label') || '').includes('选行'),
    { role: await grid.getAttribute('role'), label: await grid.getAttribute('aria-label') })
  await grid.focus()
  await page.keyboard.press('ArrowDown')
  await page.waitForTimeout(200)
  h.check('方向键在插件表格里选行', (await page.locator('.plg-kb-on').count()) === 1)
  await page.keyboard.press('Shift+F10')
  await page.waitForSelector('.plg-kb-menu button', { timeout: 5000 })
  h.check('Shift+F10 打开动作菜单',
    (await page.locator('.plg-kb-menu button').count()) >= 1)
  await page.keyboard.press('Escape')
  await page.waitForTimeout(200)
  h.check('Esc 关闭菜单并留在表格', (await page.locator('.plg-kb-menu button:visible').count()) === 0 &&
    await grid.evaluate((el) => el === document.activeElement))
  await h.shot(page, 'a11y-plugin-grid')

  h.check('无 JS 错误', errs.length === 0, errs)
  await ctx.close()

  // ---------------------------------------------------------------- 手机
  const m = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await h.login(m.page)
  await m.page.goto(h.A + '/#/agents')
  await m.page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  await m.page.locator('.table-wrap').focus()
  await m.page.keyboard.press('ArrowDown')
  await m.page.waitForTimeout(200)
  h.check('手机也能用方向键选行', (await m.page.locator('.el-table__body tr.current-row').count()) === 1)
  await m.page.keyboard.press('Shift+F10')
  await m.page.waitForSelector('.ctx-menu', { timeout: 5000 })
  const menuBox = await m.page.locator('.ctx-menu').boundingBox()
  h.check('手机菜单不出屏', !!menuBox && menuBox.x >= 0 && menuBox.x + menuBox.width <= 390,
    menuBox)
  await h.shot(m.page, 'a11y-phone')
  await m.ctx.close()

  await b.close()
  h.finish()
})()

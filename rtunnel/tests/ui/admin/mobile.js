// 手机（390×844）场景：底部导航遮挡、列表横向滚动、页头挤压、弹窗溢出
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { ctx, page, errs } = await h.openPage(b, {
    viewport: { width: 390, height: 844 }, isMobile: true, hasTouch: true,
  })
  await h.login(page)
  const goto = async (path) => {
    await page.goto(h.A + '/#/' + path)
    await page.waitForTimeout(1200)
  }

  // ---------------------------------------------------------------- AI 助手页
  await goto('assistant')
  await page.waitForSelector('.composer-inner', { timeout: 20000 })
  const home = await page.evaluate(() => {
    const c = document.querySelector('.composer-inner').getBoundingClientRect()
    const bar = document.querySelector('.tabbar').getBoundingClientRect()
    const chips = document.querySelector('.ai-chat .empty .chips')
    const rows = new Set(Array.from(document.querySelectorAll('.ai-chat .chip'))
      .map((e) => Math.round(e.getBoundingClientRect().top)))
    return {
      composerBottom: Math.round(c.bottom),
      barTop: Math.round(bar.top),
      chipRows: rows.size,
      chipScroll: chips ? chips.scrollWidth > chips.clientWidth + 2 : false,
      chipH: document.querySelector('.ai-chat .chip') ?
        Math.round(document.querySelector('.ai-chat .chip').getBoundingClientRect().height) : 0,
    }
  })
  h.check('AI 输入框完整露在底栏上方', home.composerBottom <= home.barTop, home)
  h.check('建议问题横排一屏一行', home.chipRows === 1, home)
  h.check('建议问题可横向滑动', home.chipScroll, home)
  h.check('建议按钮是触摸尺寸', home.chipH >= 28 && home.chipH <= 44, home.chipH)

  // ---------------------------------------------------------------- 设备列表
  await goto('agents')
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  const agents = await page.evaluate(() => {
    const body = document.querySelector('.el-table__body-wrapper')
    const row = document.querySelector('.el-table__body tbody tr')
    return {
      hScroll: body ? body.scrollWidth - body.clientWidth : -1,
      status: row ? (row.innerText.includes('在线') || row.innerText.includes('离线')) : false,
      hasDevid: !!(row && row.querySelector('.nm-sub')),
      hasMore: !!(row && row.querySelector('.more-btn')),
      pagePadBottom: getComputedStyle(document.querySelector('.page')).paddingBottom,
    }
  })
  h.check('设备表没有横向滚动', agents.hScroll <= 2, agents.hScroll)
  h.check('手机行内能看到在线状态', agents.status, agents)
  h.check('设备 ID 作为名称副行', agents.hasDevid, agents)
  h.check('每行有操作菜单按钮', agents.hasMore, agents)
  h.check('页面给底栏留了内边距', parseInt(agents.pagePadBottom, 10) >= 56, agents.pagePadBottom)
  await h.shot(page, 'mobile-agents')

  // ---------------------------------------------------------------- 部署页头
  await goto('deploy')
  await page.waitForSelector('.sec-t', { timeout: 20000 })
  const dep = await page.evaluate(() => {
    const head = document.querySelector('.panel-head')
    const title = head.querySelector('h2').getBoundingClientRect()
    const desc = head.querySelector('.muted').getBoundingClientRect()
    const btns = Array.from(head.querySelectorAll('button')).map((e) => e.getBoundingClientRect())
    return {
      titleW: Math.round(title.width), titleH: Math.round(title.height),
      descW: Math.round(desc.width),
      btnsIn: btns.every((r) => r.right <= window.innerWidth + 1 && r.left >= 0),
      btnCount: btns.length,
      secH: Math.round(document.querySelector('.sec-t').getBoundingClientRect().height),
      descAboveBtn: desc.bottom <= (btns.length ? btns[0].top : 1e9),
    }
  })
  h.check('页头标题没有被挤成竖排', dep.titleH < 30 && dep.titleW > 30, dep)
  h.check('页头说明独占一行', dep.descW > 250, dep)
  h.check('页头按钮都在屏幕内', dep.btnsIn && dep.btnCount === 3, dep)
  h.check('说明在按钮上方', dep.descAboveBtn, dep)
  h.check('分节标题横排', dep.secH < 30, dep.secH)

  // 弹窗不超出屏幕
  await page.locator('button:has-text("登记主机")').first().click()
  await page.waitForSelector('.el-dialog', { timeout: 8000 })
  const dlg = await page.evaluate(() => {
    const r = document.querySelector('.el-dialog').getBoundingClientRect()
    return { left: Math.round(r.left), right: Math.round(r.right), vw: window.innerWidth }
  })
  h.check('弹窗在屏幕内', dlg.left >= 0 && dlg.right <= dlg.vw, dlg)
  await page.locator('.el-dialog__headerbtn').click()
  await page.waitForTimeout(400)

  // ---------------------------------------------------------------- 设备页签溢出
  await goto('agents/' + h.DEV)
  await page.waitForSelector('.dev-tabbar', { timeout: 20000 })
  const tabbar = await page.evaluate(() => {
    const bar = document.querySelector('.dev-tabbar')
    const labels = Array.from(bar.querySelectorAll('.dev-tab')).map((e) => e.innerText.trim())
    return {
      labels,
      hScroll: bar.scrollWidth - bar.clientWidth,
      oldTabs: document.querySelectorAll('.dev-tabs').length,
    }
  })
  h.check('手机页签是 4+更多', tabbar.labels.slice(0, 4).join(',') === '概览,监控,文件,插件' &&
    tabbar.labels[4] === '更多', tabbar.labels)
  h.check('手机页签不用横向滑', tabbar.hScroll <= 2, tabbar.hScroll)
  h.check('手机不再渲染 el-tabs 页签条', tabbar.oldTabs === 0, tabbar.oldTabs)

  await page.locator('.dev-tabbar .dev-tab', { hasText: '监控' }).click()
  await page.waitForTimeout(600)
  h.check('点常用页签切换并高亮',
    (await page.locator('.dev-tabbar .dev-tab.on').innerText()).trim() === '监控' &&
    new URL(page.url()).hash.includes('tab=monitor'), page.url())

  await page.locator('.dev-tabbar .dev-tab-more .dev-tab').click()
  await page.waitForSelector('.el-dropdown-menu__item:visible', { timeout: 5000 })
  const moreItems = await page.locator('.el-dropdown-menu:visible .el-dropdown-menu__item').allInnerTexts()
  h.check('更多里有其余页签且没有旧串口', ['能力']
    .every((x) => moreItems.some((t) => t.trim() === x)) && !moreItems.some((t) => t.trim() === '串口'), moreItems)
  await page.locator('.el-dropdown-menu:visible .el-dropdown-menu__item', { hasText: '能力' }).click()
  await page.waitForTimeout(700)
  h.check('从更多切换后触发按钮显示当前页',
    (await page.locator('.dev-tabbar .dev-tab-more .dev-tab').innerText()).includes('能力') &&
    new URL(page.url()).hash.includes('tab=caps'), page.url())
  await h.shot(page, 'mobile-tabbar')

  // ---------------------------------------------------------------- 手机端插件选择
  await goto('agents/' + h.DEV + '?tab=plugins')
  await page.waitForSelector('.plg-view', { timeout: 25000 })
  await page.waitForTimeout(1200)
  h.check('手机端插件用下拉不用页签条',
    (await page.locator('.plg-plugins').count()) === 0 && (await page.locator('.plg-plugins-sel').count()) === 1, '')
  const selW = await page.locator('.plg-plugins-sel').evaluate((e) => Math.round(e.getBoundingClientRect().width))
  h.check('插件下拉不超出屏幕', selW <= 370, selW)
  // 下拉里能换插件，且换完页面跟着变
  await page.locator('.plg-plugins-sel').click()
  await page.waitForSelector('.el-select-dropdown__item:visible', { timeout: 5000 })
  await page.locator('.el-select-dropdown__item:visible', { hasText: '服务管理' }).first().click()
  await page.waitForTimeout(1500)
  // 手机上 meta 行不显示插件 id（省一行高度），改看下拉的当前值
  h.check('下拉选服务管理后切到该插件',
    new URL(page.url()).hash.includes('plugin=sysop-svc') &&
    /服务管理/.test(await page.locator('.plg-plugins-sel').innerText()), page.url())
  await h.shot(page, 'mobile-plugin-select')

  // 设备页头：12 位 devid 加两个标签后，刷新/更多曾被挤到第二行孤零零站着
  const dh = await page.locator('.dh-top').evaluate((e) => {
    // 各子元素高度不同（圆形按钮 32、标签 24），按垂直中心判断是否同一行
    const centers = [...e.children]
      .map((c) => c.getBoundingClientRect())
      .filter((b) => b.height > 10)
      .map((b) => b.top + b.height / 2)
    const spread = centers.length ? Math.max(...centers) - Math.min(...centers) : 0
    return { spread: Math.round(spread), h: Math.round(e.getBoundingClientRect().height) }
  })
  h.check('设备页头保持一行', dh.spread <= 4 && dh.h < 46, dh)

  // ---------------------------------------------------------------- 文件工具栏
  await goto('agents/' + h.DEV + '?tab=file')
  await page.waitForSelector('.fs-host .ibtn', { timeout: 25000 })
  await page.waitForTimeout(600)
  // fs-ui 挂在 open shadow root 里，document.querySelector 看不到，必须用 locator
  const tools = await page.locator('.fs-host .ibtn').evaluateAll((els) => {
    const vis = els.map((e) => Math.round(e.getBoundingClientRect().height)).filter((h) => h > 0)
    return { n: vis.length, min: vis.length ? Math.min(...vis) : 0 }
  })
  h.check('文件工具栏按钮达到 36px', tools.n > 0 && tools.min >= 36, tools)
  await h.shot(page, 'mobile-files')

  // ---------------------------------------------------------------- 分发页头顺序
  await goto('distribute')
  await page.waitForSelector('.panel-head', { timeout: 20000 })
  const dist = await page.evaluate(() => {
    const head = document.querySelector('.panel-head')
    const desc = head.querySelector('.muted').getBoundingClientRect()
    const input = head.querySelector('.el-input').getBoundingClientRect()
    const btn = head.querySelector('button').getBoundingClientRect()
    return {
      descAboveInput: desc.bottom <= input.top + 1,
      inputAndButtonSameRow: Math.abs(input.top - btn.top) < 8,
      inputRight: Math.round(input.right), btnRight: Math.round(btn.right), vw: window.innerWidth,
    }
  })
  h.check('分发说明位于控件上方', dist.descAboveInput, dist)
  h.check('搜索与刷新同一行', dist.inputAndButtonSameRow, dist)
  h.check('分发页控件不出屏', dist.btnRight <= dist.vw, dist)
  await h.shot(page, 'mobile-distribute')

  h.check('无 JS 错误', errs.length === 0, errs)
  await ctx.close()
  await b.close()
  h.finish()
})()

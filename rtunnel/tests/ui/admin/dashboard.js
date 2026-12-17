// 首页仪表盘：常用入口（只列入口，不内嵌操作表单）+ 待处理 + 统计 + 事件，且默认落地在 /
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  // 登录后直接落在仪表盘，而不是助手页
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.cards', { timeout: 30000 })
  h.check('首页是仪表盘', (await p.locator('.cards .stat').count()) >= 4)
  h.check('首页不嵌 AI 对话', (await p.locator('.ai-chat').count()) === 0)
  h.check('旧概览地址落到首页', await (async () => {
    await p.goto(h.A + '/#/overview')
    await p.waitForTimeout(600)
    return /#\/$/.test(p.url()) || p.url().endsWith('#/')
  })(), p.url())

  // ---------------------------------------------------------------- 常用入口
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.quick', { timeout: 20000 })
  const qcards = await p.locator('.quick-card').allInnerTexts()
  h.check('常用入口列出多个功能入口', qcards.length >= 6, qcards.length)
  h.check('入口含部署/设备/文件/插件/助手',
    ['部署安装', '设备管理', '文件仓库', '插件中心', 'AI 助手']
      .every((x) => qcards.some((t) => t.includes(x))), qcards)
  h.check('仪表盘不内嵌部署表单', (await p.locator('.dq-form').count()) === 0)
  h.check('仪表盘不内嵌设备搜索', (await p.locator('.devq').count()) === 0)

  // 入口只做跳转：部署 → 部署页
  await p.locator('.quick-card', { hasText: '部署安装' }).click()
  await p.waitForTimeout(800)
  h.check('部署入口跳到部署页', p.url().includes('#/deploy') && (await p.locator('.dep-form').count()) > 0,
    p.url())

  // 设备入口 → 设备列表
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.quick', { timeout: 20000 })
  await p.locator('.quick-card', { hasText: '设备管理' }).click()
  await p.waitForTimeout(800)
  h.check('设备入口跳到设备列表', p.url().includes('#/agents'), p.url())

  // AI 助手入口 → 助手页
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.quick', { timeout: 20000 })
  await h.shot(p, 'dashboard')
  await p.locator('.quick-card', { hasText: 'AI 助手' }).click()
  await p.waitForTimeout(900)
  h.check('AI 助手入口打开助手页',
    p.url().includes('#/assistant') && (await p.locator('.ai-chat').count()) === 1, p.url())

  // ---------------------------------------------------------------- 手机布局
  await p.setViewportSize({ width: 390, height: 844 })
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.quick', { timeout: 20000 })
  const m = await p.evaluate(() => {
    const cards = Array.from(document.querySelectorAll('.quick-card')).map((e) => e.getBoundingClientRect())
    return {
      n: cards.length,
      stacked: cards.length > 1 && Math.abs(cards[0].left - cards[1].left) < 2,
      overflow: document.documentElement.scrollWidth - window.innerWidth,
      cardW: cards.length ? Math.round(cards[0].width) : 0,
      vw: window.innerWidth,
    }
  })
  h.check('手机入口卡片单列排列', m.stacked, m)
  h.check('手机没有横向溢出', m.overflow <= 2, m)
  h.check('手机卡片不超出屏幕', m.cardW > 0 && m.cardW <= m.vw, m)

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

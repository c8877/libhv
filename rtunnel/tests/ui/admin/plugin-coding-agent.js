// coding-agent 插件页：总览展示 Node/npm 与各 Agent 当前/可升级版本，
// 用 el-tabs 按 Agent 分页组织安装、更新、配置与测试，避免所有卡片堆在一页。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=coding-agent',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-tabs', { timeout: 30000 })
  await p.waitForTimeout(1200)

  const tabs = (await p.locator('.plg-tabs .el-tabs__item').allInnerTexts()).map((x) => x.trim())
  h.check('编程 Agent 用 el-tabs 分页',
    tabs.length === 5 && ['总览', 'codebuddy', 'kimi', 'deepseek', 'custom'].every((x) => tabs.includes(x)), tabs)
  h.check('没有未知卡片类型', (await p.locator('.plg-hint', { hasText: '未知卡片类型' }).count()) === 0, '')

  // ---- 总览：运行环境 + 版本表
  const pane = () => p.locator('.plg-tabs .el-tab-pane:visible').first()
  const cardOf = (title) => pane().locator('.plg-card').filter({
    has: p.locator('.plg-card-t', { hasText: title }),
  }).first()

  await pane().locator('.plg-table tbody tr').first().waitFor({ timeout: 40000 })
  const rtCard = cardOf('运行环境')
  await rtCard.locator('.el-descriptions').waitFor({ timeout: 15000 })
  const rtText = (await rtCard.locator('.el-descriptions').innerText()).replace(/\s+/g, ' ')
  h.check('总览显示 Node/npm 版本与路径',
    /Node 版本/.test(rtText) && /Node 路径/.test(rtText) && /npm 版本/.test(rtText) &&
    /npm 路径/.test(rtText) && /Node 版本[^—]{0,10}\d+\.\d+/.test(rtText),
    rtText.slice(0, 200))

  const verCard = cardOf('编程 Agent 版本')
  const heads = (await verCard.locator('th').allInnerTexts()).map((x) => x.trim())
  h.check('版本表含当前/已安装/可升级版本列',
    ['Agent', '可用', '当前版本', '已安装版本', '可升级版本', '可升级', '检测说明', '安装包']
      .every((x) => heads.includes(x)), heads)
  const rows = await verCard.locator('tbody tr').count()
  const cbRow = (await verCard.locator('tbody tr', { hasText: 'codebuddy' }).first().innerText()).replace(/\s+/g, ' ')
  h.check('版本表列出四个 Agent 且有当前版本',
    rows >= 4 && /codebuddy/.test(cbRow) && /\d+\.\d+/.test(cbRow),
    { rows, cbRow: cbRow.slice(0, 160) })
  h.check('版本表显示安装包', /@tencent-ai\/codebuddy-code/.test(cbRow), cbRow.slice(0, 160))
  await h.shot(p, 'coding-agent-overview')

  // ---- 各 Agent 页签：状态卡 + 安装/更新/配置/测试卡片
  for (const ag of ['codebuddy', 'kimi', 'deepseek', 'custom']) {
    await p.locator('.plg-tabs .el-tabs__item', { hasText: ag }).first().click()
    await p.waitForTimeout(500)
    await pane().locator('.plg-card').filter({ hasText: '版本与状态' }).first()
      .locator('.el-descriptions').waitFor({ timeout: 40000 })
    const status = (await cardOf('版本与状态').locator('.el-descriptions').innerText()).replace(/\s+/g, ' ')
    h.check(`${ag} 状态显示版本与可升级版本`,
      /当前版本/.test(status) && /已安装版本/.test(status) && /可升级版本/.test(status) &&
      /Node 版本/.test(status) && /可升级/.test(status), status.slice(0, 200))
    const titles = (await pane().locator('.plg-card-t').allInnerTexts()).map((x) => x.trim())
    h.check(`${ag} 页签含安装/更新/配置/测试卡片`,
      [`安装 ${ag}`, `更新 ${ag}`, `配置 ${ag}`, `测试 ${ag}`, '当前配置'].every((x) => titles.includes(x)),
      titles)
    const forms = await pane().locator('.plg-card .el-form').count()
    h.check(`${ag} 表单渲染`, forms >= 3, forms)
    const errAlerts = await pane().locator('.plg-card .el-alert--error:visible').count()
    h.check(`${ag} 没有加载报错`, errAlerts === 0, errAlerts)
  }

  await h.shot(p, 'coding-agent-tabs')

  // ---- 手机端：页签可切换，页面不横向滚动
  await p.setViewportSize({ width: 390, height: 844 })
  await p.reload({ waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-tabs', { timeout: 30000 })
  await p.waitForTimeout(1000)
  await p.locator('.plg-tabs .el-tabs__item', { hasText: 'deepseek' }).first().click()
  await p.waitForTimeout(1200)
  const over = await p.evaluate(() => ({ d: document.documentElement.scrollWidth, w: window.innerWidth }))
  h.check('手机端页签页面不横向滚动', over.d <= over.w + 2, over)
  await h.shot(p, 'coding-agent-tabs-mobile')

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

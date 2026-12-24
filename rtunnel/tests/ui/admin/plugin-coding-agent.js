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

  // ---- 各 Agent 页签：状态卡 + 安装/更新卡片；codebuddy/kimi/deepseek 为会话工作台，custom 保留表单
  const CHAT_TITLES = { codebuddy: 'CodeBuddy Code 会话', kimi: 'Kimi Code 会话', deepseek: 'DeepSeek Harness 会话' }
  const CFG_LABELS = {
    codebuddy: ['API Key', 'Base URL', '大模型', '推理强度', '上下文', '编程权限'],
    kimi: ['API Key', 'Base URL', '大模型', '模型规格', '编程权限'],
    deepseek: ['API Key', 'Base URL', '大模型', '模型规格 / 推理强度', '编程权限'],
  }
  for (const ag of ['codebuddy', 'kimi', 'deepseek', 'custom']) {
    await p.locator('.plg-tabs .el-tabs__item', { hasText: ag }).first().click()
    await p.waitForTimeout(500)
    await pane().locator('.plg-card').filter({ hasText: '版本与状态' }).first()
      .locator('.el-descriptions').waitFor({ timeout: 40000 })
    const status = (await cardOf('版本与状态').locator('.el-descriptions').innerText()).replace(/\s+/g, ' ')
    h.check(ag + ' 状态显示版本与可升级版本',
      /当前版本/.test(status) && /已安装版本/.test(status) && /可升级版本/.test(status) &&
      /Node 版本/.test(status) && /可升级/.test(status), status.slice(0, 200))
    const titles = (await pane().locator('.plg-card-t').allInnerTexts()).map((x) => x.trim())
    const chatTitle = CHAT_TITLES[ag]
    const wantTitles = ag === 'custom'
      ? ['安装 custom', '更新 custom', '配置 custom', '测试 custom', '当前配置']
      : ['安装 ' + ag, '更新 ' + ag, chatTitle, '当前配置', '高级配置（命令与运行参数）']
    h.check(ag + ' 页签卡片齐全', wantTitles.every((x) => titles.includes(x)), titles)
    if (ag !== 'custom') {
      const hc = cardOf(chatTitle)
      h.check(ag + ' 页签用 harness_chat 会话工作台',
        (await hc.locator('.plg-harness').count()) === 1, '')
      const sideText = await hc.locator('.harness-side').innerText().catch(() => '')
      h.check(ag + ' 侧栏有新会话与最近会话',
        (await hc.locator('.harness-side .harness-new').count()) === 1 &&
        /最近会话/.test(sideText) &&
        (await hc.locator('.harness-sess, .harness-sess-empty').count()) >= 1, sideText.slice(0, 120))
      h.check(ag + ' 输入区含模型/规格/权限选择与发送',
        (await hc.locator('.harness-input textarea').count()) === 1 &&
        (await hc.locator('.harness-selects .el-select').count()) === 3 &&
        (await hc.locator('.harness-send').count()) === 1, '')
      const brand = (await hc.locator('.harness-brand').first().innerText()).replace(/\s+/g, ' ')
      const product = ag === 'codebuddy' ? 'CodeBuddy Code' : (ag === 'kimi' ? 'Kimi Code' : 'DeepSeek Harness')
      h.check(ag + ' 会话品牌与文案按 Agent 区分',
        brand.includes(ag) && brand.includes(ag === 'deepseek' ? 'HARNESS' : 'CODE'), brand)
      const ph = await hc.locator('.harness-input textarea').getAttribute('placeholder')
      h.check(ag + ' 输入占位提示包含产品名', String(ph || '').includes(product), ph)
      const emptyText = await hc.locator('.harness-empty').innerText().catch(() => '')
      h.check(ag + ' 空态提示', /探索未至之境/.test(emptyText) && emptyText.includes(product),
        emptyText.slice(0, 120))
      await hc.locator('.harness-head .el-button', { hasText: '配置' }).first().click()
      const dr = p.locator('.el-drawer:visible').filter({ hasText: '模型配置 · ' + ag }).last()
      await dr.waitFor({ timeout: 10000 })
      await p.waitForTimeout(400)
      const dlabels = (await dr.locator('.el-form-item__label').allInnerTexts()).map((x) => x.trim())
      h.check(ag + ' 配置抽屉字段',
        CFG_LABELS[ag].every((x) => dlabels.includes(x)), dlabels)
      const dpw = await dr.locator('input[type="password"]').count()
      h.check(ag + ' 配置抽屉 API Key 为密码框', dpw >= 1, dpw)
      await dr.locator('.el-button', { hasText: '取消' }).click()
      await p.waitForTimeout(400)
      const advCard = cardOf('高级配置（命令与运行参数）')
      h.check(ag + ' 高级配置卡片可折叠', (await advCard.count()) === 1, '')
      h.check(ag + ' 高级配置默认折叠',
        (await advCard.locator('.plg-card-body:visible').count()) === 0, '')
    } else {
      const cfgCard = cardOf('配置 custom')
      const labels = (await cfgCard.locator('.el-form-item__label').allInnerTexts()).map((x) => x.trim())
      h.check('custom 保留命令/参数/默认模型字段',
        ['命令', '参数模板', '默认模型', '设为默认'].every((x) => labels.includes(x)), labels)
    }
    const errAlerts = await pane().locator('.plg-card .el-alert--error:visible').count()
    h.check(ag + ' 没有加载报错', errAlerts === 0, errAlerts)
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
  const mhc = cardOf('DeepSeek Harness 会话')
  h.check('手机端 deepseek 会话默认只显示输入区',
    (await mhc.locator('.harness-side').count()) === 0 &&
    (await mhc.locator('.harness-input textarea').count()) === 1, '')
  await mhc.locator('.harness-head .el-button', { hasText: '会话' }).first().click()
  const mdr = p.locator('.el-drawer:visible').filter({ hasText: '最近会话' }).last()
  await mdr.waitFor({ timeout: 10000 })
  await p.waitForTimeout(400)
  h.check('手机端可打开会话侧栏抽屉',
    (await mdr.locator('.harness-new').count()) === 1 &&
    (await mdr.locator('.harness-sess, .harness-sess-empty').count()) >= 1, '')
  await h.shot(p, 'coding-agent-tabs-mobile')
  await mdr.locator('.el-button', { hasText: '关闭' }).click()
  await p.waitForTimeout(400)
  for (const ag of ['codebuddy', 'kimi']) {
    await p.locator('.plg-tabs .el-tabs__item', { hasText: ag }).first().click()
    await p.waitForTimeout(900)
    const mTitle = CHAT_TITLES[ag]
    const mCard = cardOf(mTitle)
    const ph = await mCard.locator('.harness-input textarea').getAttribute('placeholder')
    const over2 = await p.evaluate(() => ({ d: document.documentElement.scrollWidth, w: window.innerWidth }))
    h.check('手机端 ' + ag + ' 会话工作台正常',
      (await mCard.locator('.plg-harness').count()) === 1 &&
      (await mCard.locator('.harness-side').count()) === 0 &&
      String(ph || '').includes(ag === 'codebuddy' ? 'CodeBuddy Code' : 'Kimi Code') &&
      over2.d <= over2.w + 2, { ph, over2 })
  }

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

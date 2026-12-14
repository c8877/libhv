// 首页仪表盘：常用输入（部署 agent / 找设备）+ 待处理 + 统计 + 事件，且默认落地在 /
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

  // ---------------------------------------------------------------- 常用操作
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.quick', { timeout: 20000 })
  h.check('有部署与设备两张常用卡', (await p.locator('.quick-card').count()) === 2)
  h.check('常用卡有完整页入口', (await p.locator('.qc-link').count()) === 2)

  // 部署卡：字段齐全、relay 地址已预填、按钮可用
  const dep = await p.evaluate(() => {
    const card = document.querySelectorAll('.quick-card')[0]
    const labels = Array.from(card.querySelectorAll('.el-form-item__label')).map((e) => e.innerText.trim())
    const btn = Array.from(card.querySelectorAll('button')).find((e) => e.innerText.includes('生成安装命令'))
    return {
      labels,
      server: card.querySelector('.el-input__inner') ? card.querySelector('.el-input__inner').value : '',
      hasBtn: !!btn,
      btnDisabled: btn ? btn.disabled : true,
      radios: card.querySelectorAll('.dq-form .el-radio-button').length,
    }
  })
  h.check('部署卡有安装目标与设备侧字段', ['安装目标', '安装包', 'relay 地址', '允许端口', '令牌有效期']
    .every((x) => dep.labels.includes(x)), dep.labels)
  h.check('部署卡预填 relay 地址', /:\d+$/.test(dep.server), dep.server)
  h.check('部署卡有目标/变体两组单选与生成按钮', dep.radios === 4 && dep.hasBtn && !dep.btnDisabled, dep)

  // 设备卡：输入即查，点一行进详情
  const devq = p.locator('.devq .el-input__inner').first()
  await devq.fill(h.DEV)
  await p.waitForTimeout(900)
  const rows = p.locator('.devq .dev-row')
  const n = await rows.count()
  h.check('设备卡按输入返回结果', n >= 1, n)
  h.check('结果里有目标设备', (await rows.first().innerText()).includes(h.DEV))
  await rows.first().click()
  await p.waitForTimeout(800)
  h.check('点设备行进入详情', p.url().includes('#/agents/' + h.DEV), p.url())

  // 搜索回车跳到完整列表，并带筛选条件
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.devq', { timeout: 20000 })
  await p.locator('.devq .el-input__inner').first().fill(h.DEV)
  await p.locator('.devq .el-input__inner').first().press('Enter')
  await p.waitForTimeout(900)
  h.check('回车打开设备列表并带 q', p.url().includes('#/agents?q=' + h.DEV), p.url())

  // ---------------------------------------------------------------- 诊断入口
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.quick', { timeout: 20000 })
  await h.shot(p, 'dashboard')
  await p.locator('button', { hasText: 'AI 诊断' }).first().click()
  await p.waitForTimeout(900)
  h.check('AI 诊断打开助手页', p.url().includes('#/assistant') && (await p.locator('.ai-chat').count()) === 1,
    p.url())

  // ---------------------------------------------------------------- 手机单列
  await p.setViewportSize({ width: 390, height: 844 })
  await p.goto(h.A + '/#/')
  await p.waitForSelector('.quick', { timeout: 20000 })
  const m = await p.evaluate(() => {
    const cards = Array.from(document.querySelectorAll('.quick-card')).map((e) => e.getBoundingClientRect())
    return {
      stacked: cards.length === 2 && Math.abs(cards[0].left - cards[1].left) < 2,
      overflow: document.documentElement.scrollWidth - window.innerWidth,
      cardW: cards.length ? Math.round(cards[0].width) : 0,
      vw: window.innerWidth,
    }
  })
  h.check('手机常用卡上下排列', m.stacked, m)
  h.check('手机没有横向溢出', m.overflow <= 2, m)
  h.check('手机卡片不超出屏幕', m.cardW > 0 && m.cardW <= m.vw, m)

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

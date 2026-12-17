// sysop-host：系统概览指标条 + 抽屉式修改入口（主机名/时间/资源限制/core/RTC）。
// 测试机上 agent 不是 root，写操作会失败；这里只验证入口、预填与确认文案。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-host',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-stats', { timeout: 30000 })
  await p.waitForTimeout(1500)

  // 单分组不再显示分组胶囊；首屏是概览指标条 + 抽屉式修改入口
  h.check('单分组不显示分组胶囊', (await p.locator('.plg-cats').count()) === 0, '')
  const statsCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '系统概览' }) }).first()
  const stats = (await statsCard.locator('.plg-stats').innerText()).replace(/\s+/g, ' ')
  h.check('概览含主机名/内核/时区/RTC', /主机名/.test(stats) && /内核/.test(stats) &&
    /时区/.test(stats) && /RTC/.test(stats), stats.slice(0, 160))
  const compactCard = statsCard.locator('.plg-stat.plg-stat-compact')
  const compactFont = await compactCard.locator('.el-statistic__number').first()
    .evaluate((el) => parseFloat(getComputedStyle(el).fontSize)).catch(() => 0)
  h.check('概览长文本使用紧凑字号', (await compactCard.count()) >= 1 && compactFont > 0 && compactFont <= 14,
    { compact: await compactCard.count(), compactFont })
  h.check('首屏不再有常驻表单', (await p.locator('.plg-cards .el-form').count()) === 0, '')

  const titles = (await p.locator('.plg-cards > .plg-card .plg-card-t').allInnerTexts()).map((x) => x.trim())
  h.check('包含资源限制/core/RTC 卡片',
    ['资源限制', '修改限制', 'core 配置', '修改 core 配置', 'RTC 状态', '时钟同步', '转储文件']
      .every((x) => titles.some((t) => t.includes(x))),
    titles.join(','))

  const cardOf = (title) => p.locator('.plg-card').filter({
    has: p.locator('.plg-card-t', { hasText: title }),
  }).first()
  const openDrawer = async (title) => {
    const c = cardOf(title)
    await c.locator('.plg-drawer-entry button').first().click()
    await p.waitForSelector('.plg-form-drawer:visible', { timeout: 8000 })
    await p.waitForTimeout(450)
    return p.locator('.plg-form-drawer:visible')
  }
  const closeDrawer = async () => {
    await p.keyboard.press('Escape')
    await p.waitForTimeout(350)
  }

  // ---- 改主机名：抽屉预填当前值，确认框写清后果
  const nameDrawer = await openDrawer('修改主机名')
  const nameInput = nameDrawer.locator('.el-form-item').filter({ hasText: '主机名' }).locator('input').first()
  h.check('改主机名预填当前值', (await nameInput.inputValue()).length > 0, await nameInput.inputValue())
  await nameInput.fill('uitest-host')
  await nameDrawer.locator('button', { hasText: '保存' }).click()
  await p.waitForSelector('.el-message-box', { timeout: 8000 })
  const box = (await p.locator('.el-message-box').innerText()).replace(/\s+/g, ' ')
  h.check('改主机名确认说明影响', /主机名/.test(box) && /(服务|影响)/.test(box), box.slice(0, 90))
  await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
  await p.waitForTimeout(300)
  await closeDrawer()
  await h.shot(p, 'host-drawer-name')

  // ---- 校时：抽屉有时间戳字段且预填
  const timeDrawer = await openDrawer('设置时间')
  const epoch = timeDrawer.locator('.el-form-item').filter({ hasText: 'Unix 时间戳' }).locator('input').first()
  h.check('校时抽屉有时间戳字段并预填', (await epoch.count()) > 0 &&
    Number(await epoch.inputValue()) > 1000000000, await epoch.inputValue())
  await closeDrawer()

  // ---- rlimit：表有行；抽屉里有 PID/限制项/软/硬，且只给可推断字段挂 ✦
  const rl = cardOf('资源限制')
  h.check('rlimit 表有行', (await rl.locator('.plg-table tbody tr').count()) > 0)
  const rlDrawer = await openDrawer('修改限制')
  const rlFields = (await rlDrawer.locator('.el-form-item__label').allInnerTexts()).map((x) => x.trim())
  h.check('改限制抽屉有 PID/限制项/软/硬',
    ['PID', '限制项', '软限制', '硬限制'].every((x) => rlFields.some((t) => t.includes(x))), rlFields.join(','))
  const rlAi = await rlDrawer.locator('.ai-dot').count()
  h.check('rlimit 只给可推断字段挂 ✦', rlAi === 2, rlAi)
  await closeDrawer()

  // ---- core 配置：抽屉预填 pattern
  const coreDrawer = await openDrawer('修改 core 配置')
  const pat = coreDrawer.locator('.el-form-item').filter({ hasText: 'core_pattern' }).locator('input').first()
  h.check('core_pattern 预填当前值', (await pat.inputValue()).length > 0, await pat.inputValue())
  await closeDrawer()

  await h.shot(p, 'plugin-host')
  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

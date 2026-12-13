// sysop-host：主机与系统（主机信息、改主机名/校时/资源限制/core 的入口与确认文案）。
// 测试机上 agent 不是 root，写操作会失败；这里只验证「能发起、能读懂」，不追求真的改成功。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-host',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card', { timeout: 30000 })
  await p.waitForTimeout(1500)

  // 分组收敛：不再有「资源限制 / 崩溃转储 / RTC」三个单卡分组
  const cats = (await p.locator('.plg-cats .el-check-tag').allInnerTexts()).map((x) => x.trim())
  h.check('主机插件按任务分组', cats.includes('设备') || cats.includes('系统'), cats.join(','))
  h.check('资源限制不再是独立分组', !cats.includes('资源限制'), cats.join(','))

  // 主机信息：kv 卡要有主机名/内核/时区
  const host = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '设备信息' }) }).first()
  const hostText = (await host.innerText()).replace(/\s+/g, ' ')
  h.check('主机信息含主机名与内核', /主机名/.test(hostText) && /内核/.test(hostText), hostText.slice(0, 120))
  h.check('主机信息含时区与 RTC', /时区/.test(hostText) && /RTC|rtc/.test(hostText), hostText.slice(0, 160))

  // 系统分组里的四张常用卡
  if (!cats.includes('系统')) await p.locator('.plg-cats .el-check-tag', { hasText: '设备' }).first().click()
  else await p.locator('.plg-cats .el-check-tag', { hasText: '系统' }).first().click()
  await p.waitForTimeout(1200)
  const titles = (await p.locator('.plg-cards > .plg-card .plg-card-t').allInnerTexts()).map((x) => x.trim())
  h.check('系统分组含资源限制/core/RTC',
    ['资源限制', '修改限制', 'core 配置', '修改 core 配置', 'RTC 状态', '时钟同步']
      .every((x) => titles.some((t) => t.includes(x))),
    titles.join(','))

  // 改主机名：确认框写清后果，取消后不发请求（这张卡在「设备」分组，
  // 上一步已经切到「系统」，这里必须切回来）
  const hostCat = cats.includes('设备') ? '设备' : '系统'
  await p.locator('.plg-cats .el-check-tag', { hasText: hostCat }).first().click()
  await p.waitForTimeout(1000)
  const nameCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '修改主机名' }) }).first()
  const input = nameCard.locator('input').first()
  await input.fill('uitest-host')
  await nameCard.locator('button', { hasText: /修改|应用|保存|设置/ }).first().click()
  await p.waitForSelector('.el-message-box', { timeout: 8000 })
  const box = (await p.locator('.el-message-box').innerText()).replace(/\s+/g, ' ')
  h.check('改主机名确认说明影响', /主机名/.test(box) && /(服务|影响)/.test(box), box.slice(0, 90))
  await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
  await p.waitForTimeout(400)

  // 校时：在「设备」分组，字段是时间戳
  await p.locator('.plg-cats .el-check-tag', { hasText: hostCat }).first().click()
  await p.waitForTimeout(900)
  const timeCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '设置时间' }) }).first()
  h.check('校时表单有时间戳字段', (await timeCard.locator('.el-form-item').count()) >= 1 &&
    (await timeCard.innerText()).includes('时间'), (await timeCard.innerText()).slice(0, 80))

  // rlimit：回「系统」分组。表只读，改限制是另一张卡（pid + 项 + 软/硬）
  await p.locator('.plg-cats .el-check-tag', { hasText: '系统' }).first().click()
  await p.waitForTimeout(900)
  const rl = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '资源限制' }) }).first()
  h.check('rlimit 表有行', (await rl.locator('.plg-table tbody tr').count()) > 0)

  const rlForm = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '修改限制' }) }).first()
  const rlFields = (await rlForm.locator('.el-form-item__label').allInnerTexts()).map((x) => x.trim())
  h.check('改限制表单有 PID/限制项/软/硬',
    ['PID', '限制项'].every((x) => rlFields.some((t) => t.includes(x))), rlFields.join(','))

  // 表单 AI：rlimit 的 soft/hard 有字段级 ✦，PID 与限制项没有（不能猜）
  const rlAi = await rlForm.locator('.ai-dot').count()
  h.check('rlimit 只给可推断字段挂 ✦', rlAi === 2, rlAi)

  await h.shot(p, 'plugin-host')
  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

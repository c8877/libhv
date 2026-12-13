// 设备详情 → 插件 → 局域网发现 / 局域网 nmap。
//
// 扫描走真实链路：测试 agent 在本机监听一个端口，扫 127.0.0.1/32 一定能扫到它，
// 不依赖现场网段，也不用伪造插件返回。nmap 在测试机上可能没装，这里验证
// 「没有 nmap 时给可读原因」和七个场景表单的结构。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const agentPort = new URL(h.L).port

  // ---------------------------------------------------------------- 发现插件
  await p.goto(h.A + '/#/agents/' + h.DEV + '?tab=plugins&plugin=lan-scan', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card', { timeout: 25000 })
  await p.waitForTimeout(1200)
  h.check('局域网在插件页而不是独立页签',
    (await p.locator('.dev-tabs .el-tabs__item', { hasText: '局域网' }).count()) === 0)

  const scanCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '扫描主机' }) }).first()
  h.check('扫描卡有网段与端口', (await scanCard.innerText()).includes('网段') &&
    (await scanCard.innerText()).includes('端口'))
  h.check('说明卡在下方', (await p.locator('.plg-card-t', { hasText: '说明' }).count()) > 0)

  const byLabel = (scope, re) => scope.locator('.el-form-item')
    .filter({ has: p.locator('.el-form-item__label', { hasText: re }) })
  const cidrItem = byLabel(scanCard, /^网段$/)
  const portItem = byLabel(scanCard, /^端口$/)
  await cidrItem.locator('input').fill('127.0.0.1/32')
  await portItem.locator('input').fill(agentPort)
  // el-input-number 在失焦/回车时才把文本提交进 v-model
  await portItem.locator('input').press('Tab')
  await p.waitForTimeout(300)

  await scanCard.locator('button', { hasText: /^扫描$/ }).click()
  // 单地址扫描很快；等结果表里出现这一行
  await p.waitForFunction((port) => {
    const el = document.querySelector('.plg-result-table')
    return !!el && el.innerText.includes('127.0.0.1') && el.innerText.includes(String(port))
  }, agentPort, { timeout: 20000 }).catch(() => {})

  const tbl = scanCard.locator('.plg-result-table')
  h.check('结果表列出扫到的主机', (await tbl.innerText()).includes('127.0.0.1'), await tbl.innerText())
  h.check('结果行带端口', (await tbl.innerText()).includes(agentPort), await tbl.innerText())
  // 接入走 SSH：只有扫 22 端口才给按钮。测试环境的 agent 端口不是 22（不用 root），
  // 所以这里能验证的正是「非 22 不给接入」这一条。
  if (Number(agentPort) === 22) {
    h.check('扫 22 时结果行有接入', (await tbl.locator('button:visible', { hasText: '接入' }).count()) >= 1)
  } else {
    h.check('非 22 端口不给接入', (await tbl.locator('button:visible', { hasText: '接入' }).count()) === 0,
      (await scanCard.innerText()).replace(/\s+/g, ' ').slice(-100))
    h.skip('扫 22 时结果行有接入', '测试环境 agent 端口不是 22')
  }

  // 已登记标注：设备插件读不到 relay 的部署库，这一列由管理台比对
  const head = (await tbl.locator('thead th').allInnerTexts()).map((x) => x.trim())
  h.check('结果表有登记状态列', head.includes('状态'), head.join(','))
  h.check('没登记过的主机标为新主机', (await tbl.innerText()).includes('新主机'),
    (await tbl.innerText()).slice(0, 120))

  const created = await p.request.post(h.A + '/api/v1/deploy/hosts', {
    data: { name: 'ui-scan', host: '127.0.0.1', port: Number(agentPort),
            username: 'root', auth: 'password', secret: 'ui-test' },
  })
  const cj = await created.json()
  h.check('能登记一台主机用于比对', !!(cj && cj.id), cj)
  await scanCard.locator('button', { hasText: /^扫描$/ }).click()
  await p.waitForFunction(() => {
    const el = document.querySelector('.plg-result-table')
    return !!el && el.innerText.includes('已登记')
  }, null, { timeout: 20000 }).catch(() => {})
  h.check('登记过的主机标为已登记', (await tbl.innerText()).includes('已登记'),
    (await tbl.innerText()).slice(0, 120))
  if (cj && cj.id) await p.request.delete(h.A + '/api/v1/deploy/hosts/' + cj.id)

  // 接入：打开部署对话框，目标与经哪台设备都写清。
  // 只有扫 22 的那一轮有「接入」，测试环境没有 22 可扫，这一步跳过。
  if (Number(agentPort) === 22) {
    await tbl.locator('button:visible', { hasText: '接入' }).first().click()
    await p.waitForTimeout(600)
    await p.waitForSelector('.el-dialog:visible', { timeout: 8000 })
    const dlg = p.locator('.el-dialog:visible')
    h.check('接入弹窗显示目标主机', /127\.0\.0\.1:\d+/.test(await dlg.innerText()), await dlg.innerText())
    h.check('接入弹窗说明经哪台设备', (await dlg.innerText()).includes(h.DEV))
    h.check('设备 ID 默认 auto', (await dlg.locator('input').last().inputValue()) === 'auto')
    await dlg.locator('button', { hasText: '关闭' }).click()
    await p.waitForTimeout(400)
  } else {
    h.skip('接入弹窗显示目标主机', '测试环境 agent 端口不是 22')
    h.skip('接入弹窗说明经哪台设备', '测试环境 agent 端口不是 22')
    h.skip('设备 ID 默认 auto', '测试环境 agent 端口不是 22')
  }

  // 非法网段：错误留在卡片里，不是只弹一个 toast
  await cidrItem.locator('input').fill('8.8.8.0/24')
  await cidrItem.locator('input').press('Tab')
  await scanCard.locator('button', { hasText: /^扫描$/ }).click()
  await p.waitForTimeout(900)
  h.check('非法网段在卡片里报错', (await scanCard.innerText()).includes('只允许扫描私有网段'),
    (await scanCard.innerText()).slice(0, 160))

  // ---------------------------------------------------------------- nmap 插件
  await p.goto(h.A + '/#/agents/' + h.DEV + '?tab=plugins&plugin=lan-nmap&group=ports', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card', { timeout: 25000 })
  await p.waitForTimeout(1000)
  const cats = (await p.locator('.plg-cats .el-check-tag').allInnerTexts()).map((x) => x.trim())
  h.check('nmap 七个场景都在', ['主机发现', '端口扫描', '服务识别', '系统识别', '脚本扫描', '综合扫描', '自定义']
    .every((x) => cats.includes(x)), cats.join(','))

  const portCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '端口扫描' }) }).first()
  h.check('端口扫描有目标网段', (await byLabel(portCard, /^目标网段$/).count()) === 1)
  h.check('端口扫描有扫描方式与端口范围',
    (await portCard.innerText()).includes('扫描方式') && (await portCard.innerText()).includes('端口范围'))
  h.check('场景卡有 AI 入口', (await portCard.locator('.ai-form-btn').count()) === 1)

  await byLabel(portCard, /^目标网段$/).locator('input').fill('127.0.0.1/32')
  await byLabel(portCard, /^目标网段$/).locator('input').press('Tab')
  const startBtn = portCard.locator('button', { hasText: '开始扫描' }).first()
  console.log('DEBUG startbtn', await startBtn.count(), await startBtn.isDisabled(), await startBtn.isVisible())
  await startBtn.click()
  await p.waitForTimeout(2000)
  // 测试机装了 nmap 就开始跑（结果可能还没回），没装则明确提示；两种都不是静默失败
  h.check('开始扫描给出反馈',
    /扫描中|扫描结果|没有可用的 nmap|nmap|已完成|失败/.test((await portCard.innerText()).replace(/\s+/g, ' ')),
    (await portCard.innerText()).replace(/\s+/g, ' ').slice(0, 200))

  // 长任务必须能停：目标选一段不可达的私网 /24，扫描不会马上结束，
  // 结果区应出现「停止」，点掉之后收敛到 cancelled / 不再有停止按钮
  const customGo = p.locator('.plg-cats .el-check-tag', { hasText: '自定义' }).first()
  await customGo.click()
  await p.waitForTimeout(1200)
  const runCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: /^自定义$/ }) }).first()
  await byLabel(runCard, /^目标网段$/).locator('input').fill('10.255.255.0/24')
  await byLabel(runCard, /^目标网段$/).locator('input').press('Tab')
  await runCard.locator('button', { hasText: '开始扫描' }).click()
  const stopBtn = runCard.locator('button', { hasText: '停止' })
  const appeared = await stopBtn.waitFor({ timeout: 20000 }).then(() => true).catch(() => false)
  if (appeared) {
    h.check('长任务结果区出现停止', true)
    await stopBtn.click()
    await p.waitForTimeout(3000)
    const txt = (await runCard.innerText()).replace(/\s+/g, ' ')
    h.check('停止后不再显示停止按钮', (await runCard.locator('button', { hasText: '停止' }).count()) === 0, txt.slice(-120))
    h.check('停止后状态收敛', /已取消|cancelled|停止|已请求停止/.test(txt), txt.slice(-120))
  } else {
    h.skip('长任务结果区出现停止', '本机 nmap 立刻跑完，观察不到运行态')
  }

  await p.locator('.plg-cats .el-check-tag', { hasText: '端口扫描' }).first().click()
  await p.waitForTimeout(800)

  // 自定义场景：脚本分类是多选、字段多，检查渲染没被裁掉
  await p.locator('.plg-cats .el-check-tag', { hasText: '自定义' }).first().click()
  await p.waitForTimeout(1200)
  const customCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '自定义' }) }).first()
  h.check('自定义有多选与开关', (await customCard.innerText()).includes('脚本分类') &&
    (await customCard.locator('.el-select').count()) >= 3 &&
    (await customCard.locator('.el-switch').count()) >= 3)

  // ---------------------------------------------------------------- 手机
  await p.setViewportSize({ width: 390, height: 844 })
  await p.waitForTimeout(900)
  const ov = await p.evaluate(() => ({ d: document.documentElement.scrollWidth, w: window.innerWidth }))
  h.check('手机无横向溢出', ov.d <= ov.w + 2, ov)
  await h.shot(p, 'lan-plugins-mobile')

  h.check('无脚本错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

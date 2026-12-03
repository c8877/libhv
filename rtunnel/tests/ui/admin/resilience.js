// 连接异常：接口连续失败时出现全局横幅 + 列表就地报错，恢复后自动消失
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  const ROWS = [{
    devid: 'aa:bb:cc:dd:ee:ff', name: 'edge-01', version: '1.2.3', ip: '10.0.0.9',
    online: true, enabled: true, caps_shell: 1,
  }]
  let down = false
  let listHits = 0

  // 先让列表正常，登录后的概览请求也能走通
  await p.route(/\/api\/v1\/agents\?/, (route) => {
    listHits++
    if (down) return route.abort('failed')
    route.fulfill({
      status: 200, contentType: 'application/json',
      body: JSON.stringify({ items: ROWS, total: 1, online: 1, offline: 0 }),
    })
  })

  // 断网场景要断「整个管理接口」：只断一个接口时，其它请求成功会正确地把
  // 连续失败计数清零（单接口故障不该报连接异常）
  await p.route(/\/api\/v1\//, (route) => (down ? route.abort('failed') : route.fallback()))

  await p.goto(h.A + '/#/agents')
  await p.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  h.check('正常时不显示连接横幅', (await p.locator('.connbar').count()) === 0)

  // 断掉所有管理接口：第一次失败出就地提示，连续两次失败出全局横幅
  down = true
  await p.waitForSelector('.load-err', { timeout: 8000 })
  h.check('列表失败有就地提示', await p.locator('.load-err').isVisible())
  const alertText = await p.locator('.load-err').innerText()
  h.check('就地提示说明是加载失败', alertText.includes('列表加载失败'), alertText)
  await p.waitForSelector('.connbar', { timeout: 12000 })
  h.check('连续失败出现全局横幅', await p.locator('.connbar').isVisible())
  const bar = await p.locator('.connbar').innerText()
  h.check('横幅说明连接异常并给出重试', bar.includes('连接异常') && bar.includes('重试'), bar)
  h.check('失败时保留上一次的数据', (await p.locator('.el-table__body tbody tr').count()) === 1)
  await h.shot(p, 'resilience-banner')

  // 恢复后点横幅重试：横幅和就地提示都应消失
  down = false
  const before = listHits
  await p.locator('.connbar button', { hasText: '重试' }).click()
  await p.waitForTimeout(1500)
  h.check('重试真的重新请求了列表', listHits > before, { before, after: listHits })
  h.check('恢复后横幅消失', (await p.locator('.connbar').count()) === 0)
  h.check('恢复后就地提示消失', (await p.locator('.load-err').count()) === 0)
  h.check('恢复后数据仍在', (await p.locator('.el-table__body tbody tr').count()) === 1)

  // 页面不可见时不再轮询：切走 8 秒（超过 5s 间隔）不应有新请求
  const hitsBeforeHide = listHits
  await p.evaluate(() => {
    Object.defineProperty(document, 'hidden', { configurable: true, get: () => true })
    document.dispatchEvent(new Event('visibilitychange'))
  })
  await p.waitForTimeout(8000)
  h.check('页面不可见时暂停轮询', listHits === hitsBeforeHide, { hitsBeforeHide, now: listHits })
  await p.evaluate(() => {
    Object.defineProperty(document, 'hidden', { configurable: true, get: () => false })
    document.dispatchEvent(new Event('visibilitychange'))
  })
  await p.waitForTimeout(1200)
  h.check('恢复可见后立即补一次', listHits > hitsBeforeHide, { hitsBeforeHide, now: listHits })

  // 手机：横幅文字换行后不能撑出横向滚动
  const m = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await h.login(m.page)
  await m.page.route(/\/api\/v1\//, (route) => route.abort('failed'))
  await m.page.goto(h.A + '/#/agents')
  await m.page.waitForSelector('.connbar', { timeout: 12000 })
  const overflow = await m.page.evaluate(() => document.documentElement.scrollWidth - window.innerWidth)
  h.check('手机横幅不撑出横向滚动', overflow <= 0, overflow)
  await h.shot(m.page, 'resilience-phone')
  await m.ctx.close()

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

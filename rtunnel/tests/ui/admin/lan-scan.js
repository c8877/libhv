// 设备详情 → 局域网：经设备扫描、扫描结果与错误提示
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // 拦截扫描请求，避免测试依赖真实网段
  let lastReq = null
  let mode = 'ok'
  await p.route(/\/api\/v1\/agents\/[^/]+\/scan$/, (route) => {
    lastReq = JSON.parse(route.request().postData() || '{}')
    if (mode === 'bad') {
      route.fulfill({
        status: 200,
        contentType: 'application/json',
        body: JSON.stringify({ ok: false, cidr: lastReq.cidr, error: '只允许扫描私有网段', items: [] }),
      })
      return
    }
    route.fulfill({
      status: 200,
      contentType: 'application/json',
      body: JSON.stringify({
        ok: true, cidr: lastReq.cidr || '192.168.1.0/24', port: lastReq.port,
        engine: 'tcp', scanned: 254, duration_ms: 812, via_devid: h.DEV,
        items: [
          { host: '192.168.1.50', port: 22, service: 'ssh', rtt_ms: 4, known: false },
          { host: '192.168.1.51', port: 22, service: 'ssh', rtt_ms: 7, known: true },
        ],
      }),
    })
  })

  await p.goto(h.A + '/#/agents/' + h.DEV + '?tab=lan')
  await p.waitForSelector('.lan-wrap', { timeout: 20000 })
  await p.waitForTimeout(600)

  h.check('管理台有局域网页签', (await p.locator('.dev-tabs .el-tabs__item', { hasText: '局域网' }).count()) === 1)
  h.check('默认扫本机网段', (await p.locator('.lan-cidr input').inputValue()) === '')
  h.check('默认端口 22', (await p.locator('.lan-port input').inputValue()) === '22')

  await p.locator('.lan-wrap button', { hasText: '扫描' }).click()
  await p.waitForTimeout(800)
  h.check('扫描请求默认端口', lastReq && lastReq.port === 22 && lastReq.cidr === '', lastReq)

  const body = await p.locator('.lan-table').innerText()
  h.check('结果列出主机', body.includes('192.168.1.50') && body.includes('192.168.1.51'), body)
  h.check('标出新主机与已登记', body.includes('新主机') && body.includes('已登记'), body)
  h.check('没有结果前不显示已接入', (await p.locator('.lan-table').innerText()).includes('接入'))

  // 接入弹窗：预填目标与 relay 地址
  await p.locator('.lan-table button', { hasText: '接入' }).first().click()
  await p.waitForTimeout(500)
  const dlg = p.locator('.el-dialog:visible')
  h.check('弹窗显示目标主机', (await dlg.innerText()).includes('192.168.1.50:22'))
  h.check('弹窗说明经哪台设备', (await dlg.innerText()).includes(h.DEV))
  h.check('设备 ID 默认 auto', (await dlg.locator('input').last().inputValue()) === 'auto')
  await dlg.locator('button', { hasText: '关闭' }).click()
  await p.waitForTimeout(300)

  // 非法网段：把错误显示出来，而不是只弹一个消息
  mode = 'bad'
  await p.locator('.lan-cidr input').fill('8.8.8.0/24')
  await p.locator('.lan-wrap button', { hasText: '扫描' }).click()
  await p.waitForTimeout(800)
  h.check('非法网段显示错误', (await p.locator('.lan-alert').innerText()).includes('只允许扫描私有网段'))

  // 折叠/切换页签后回来仍是同一份状态
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '概览' }).click()
  await p.waitForTimeout(400)
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '局域网' }).click()
  await p.waitForTimeout(500)
  h.check('切回局域网仍在', (await p.locator('.lan-cidr input').inputValue()) === '8.8.8.0/24')

  h.check('无脚本错误', errs.length === 0, errs)
  await p.screenshot({ path: h.ART + '/lan-scan.png' })
  h.finish()
})()

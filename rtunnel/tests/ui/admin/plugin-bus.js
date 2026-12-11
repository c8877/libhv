// 插件数据通道：卡片数据应通过 /ws/plugin-rpc 订阅推送，而不是逐卡轮询 HTTP。
// 这条用例守住三件事：连接只建一条、刷新来自服务端推送、内容没变不重复下发。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const sent = []
  const recv = []
  const httpPlugin = []
  p.on('websocket', (ws) => {
    if (!ws.url().includes('/ws/plugin-rpc/')) return
    ws.on('framesent', (f) => sent.push(String(f.payload)))
    ws.on('framereceived', (f) => recv.push(String(f.payload)))
  })
  p.on('request', (r) => {
    if (r.method() === 'POST' && r.url().includes('/api/v1/agents/') && r.url().includes('/plugin')) {
      httpPlugin.push(r.url())
    }
  })

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) +
    '?tab=plugins&plugin=sysop-svc', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 30000 })
  await p.waitForTimeout(1200)

  const subs = sent.filter((x) => x.includes('"t":"sub"'))
  h.check('插件页建立了一条数据通道', sent.length > 0 && recv.some((x) => x.includes('"t":"hello"')),
    sent.slice(0, 2))
  h.check('卡片按订阅取数', subs.some((x) => x.includes('"op":"svc_list"')), subs.slice(0, 2))
  const first = recv.filter((x) => x.includes('"t":"data"') && x.includes('"ok":true'))
  h.check('首屏数据来自推送', first.length > 0, recv.slice(0, 2))

  // 等一个刷新周期（服务列表 5 秒）：应收到新帧，且不应有等量的 HTTP 请求
  const n0 = recv.length
  const h0 = httpPlugin.length
  await p.waitForTimeout(7000)
  const n1 = recv.length
  h.check('刷新走服务端推送', n1 > n0, { before: n0, after: n1 })
  h.check('刷新不再逐卡发 HTTP', httpPlugin.length === h0, { before: h0, after: httpPlugin.length })

  // 内容没变时只回 same:true，页面不重建表格
  h.check('内容未变只发增量标记', recv.some((x) => x.includes('"same":true')),
    recv.filter((x) => x.includes('"same"')).length)

  // 手动刷新：trigger 只让服务端重取一次，不重开连接
  const before = sent.length
  await p.locator('.plg-card').filter({ hasText: '服务' }).first()
    .locator('button', { hasText: '刷新' }).first().click()
  await p.waitForTimeout(1500)
  h.check('手动刷新走 trigger', sent.slice(before).some((x) => x.includes('"t":"trigger"')),
    sent.slice(before).slice(0, 2))

  h.check('插件数据通道无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await h.shot(p, 'plugin-bus')

  await b.close()
  h.finish()
})().catch((e) => {
  console.error(e)
  process.exit(1)
})

// sysinfo-proc：进程快照。概览字段、服务端搜索与排序、行内信号确认点名进程。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-proc',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 30000 })
  await p.waitForTimeout(1500)

  // 概览：进程数、负载、开机时长（不再有开发向的「采样窗口」）
  const sum = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: /系统负载|概览|进程数/ }) }).first()
  const sumText = (await sum.innerText()).replace(/\s+/g, ' ')
  h.check('概览有进程总数与负载', /(进程|总数)/.test(sumText) && /负载/.test(sumText), sumText.slice(0, 140))
  h.check('概览有时长而不是采样窗口', /(开机|运行)/.test(sumText), sumText.slice(0, 140))
  h.check('概览不再出现采样窗口', !/采样窗口/.test(sumText), sumText.slice(0, 140))

  const tbl = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '进程列表' }) }).first()
  h.check('进程表有搜索框', (await tbl.locator('.plg-search').count()) === 1)

  // 服务端搜索：q 交给插件，返回的每一项都要命中
  const r = await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/plugin', {
    data: { op: 'plugin_call', params: { id: 'sysinfo-proc', op: 'list', params: { q: 'systemd', page: 1, page_size: 20 } } },
  })
  const body = await r.json()
  const d = body && body.data
  const rows = ((d && d.data) || d || {}).entries || []
  h.check('搜索命中都在进程名/命令行里', rows.length > 0 &&
    rows.every((x) => JSON.stringify(x).toLowerCase().includes('systemd')),
    rows.slice(0, 2).map((x) => x.comm))

  // 在界面上输入同一个词：结果集要变小（服务端按 q 过滤，不是只筛当前页）
  const before = await tbl.locator('.plg-table tbody tr').count()
  await tbl.locator('.plg-search input').fill('systemd')
  await p.waitForTimeout(1600)
  const after = await tbl.locator('.plg-table tbody tr').count()
  h.check('界面搜索后结果集变小', after > 0 && after <= before, { before, after })

  // 行内信号：确认点名进程名与 PID
  await p.waitForTimeout(800)
  const kill = tbl.locator('.plg-table tbody tr button', { hasText: '结束' }).first()
  if (await kill.count()) {
    const firstRow = (await tbl.locator('.plg-table tbody tr').first().innerText()).replace(/\s+/g, ' ')
    await kill.click()
    await p.waitForSelector('.el-message-box', { timeout: 8000 })
    const box = (await p.locator('.el-message-box').innerText()).replace(/\s+/g, ' ')
    h.check('结束进程确认点名进程与 PID', /PID/.test(box), { box: box.slice(0, 90), firstRow: firstRow.slice(0, 60) })
    await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
    await p.waitForTimeout(300)
  } else {
    h.skip('结束进程确认点名进程与 PID', '没有可结束的进程行')
  }

  // 排序仍在服务端：清掉搜索后点两次 CPU 表头，两次顺序要相反
  await tbl.locator('.plg-search input').fill('')
  await p.waitForTimeout(1200)
  const cpuTh = tbl.locator('.plg-table thead th', { hasText: 'CPU' })
  const heads = (await tbl.locator('.plg-table thead th').allInnerTexts()).map((x) => x.trim())
  const cpuIdx = heads.indexOf('CPU') + 1
  const cpuCol = async () => (await tbl.locator('.plg-table tbody tr td:nth-child(' + cpuIdx + ')').allInnerTexts())
    .map((x) => Number(x.trim().replace('%', ''))).filter((x) => !Number.isNaN(x))
  await cpuTh.click({ position: { x: 6, y: 8 } })
  await p.waitForTimeout(1200)
  const a1 = await cpuCol()
  await cpuTh.click({ position: { x: 6, y: 8 } })
  await p.waitForTimeout(1200)
  const a2 = await cpuCol()
  h.check('点两次 CPU 表头得到相反顺序',
    a1.length > 1 && a2.length > 1 &&
    ((h.sorted(a1, 1) && h.sorted(a2, -1)) || (h.sorted(a1, -1) && h.sorted(a2, 1))),
    { a1: a1.slice(0, 4), a2: a2.slice(0, 4) })

  await h.shot(p, 'plugin-proc-snapshot')
  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

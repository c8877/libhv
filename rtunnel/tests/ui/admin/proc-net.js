// 服务端排序：设备进程、网络（TCP/UNIX/IPC）、任务列表、OTA 任务表。
// 这些表分页在服务端，排序必须由接口完成，不是只排当前页。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // ---- 进程（插件：sysinfo-proc 采样，sysop-proc 发信号） ----
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) +
    '?tab=plugins&plugin=sysinfo-proc', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 30000 })
  await p.waitForTimeout(800)

  const procHeads = (await p.locator('.plg-card .plg-table th').allInnerTexts()).map((x) => x.trim())
  h.check('进程表有状态与启动时间', procHeads.includes('状态') && procHeads.includes('启动时间'), procHeads)
  h.check('进程表有行内操作列', procHeads.includes('操作'), procHeads)

  const firstProc = p.locator('.plg-card .plg-table tbody tr').first()
  const procBtns = (await firstProc.locator('button').allInnerTexts()).map((x) => x.trim())
  h.check('进程行可发信号', procBtns.includes('结束') && procBtns.includes('强杀'), procBtns)
  await h.shot(p, 'proc-plugin')

  // 排序仍由插件服务端完成：点表头后箭头变升序，再用同一套参数取一次接口核对顺序
  const cpuHead = p.locator('.plg-card .plg-table th', { hasText: 'CPU' }).first()
  h.check('进程默认 CPU 降序', ((await cpuHead.getAttribute('class')) || '').includes('descending'),
    await cpuHead.getAttribute('class'))
  for (let i = 0; i < 3; i++) {
    await cpuHead.click({ position: { x: 6, y: 8 } })
    await p.waitForTimeout(900)
    if (((await cpuHead.getAttribute('class')) || '').includes('ascending')) break
  }
  h.check('点 CPU 表头变升序', ((await cpuHead.getAttribute('class')) || '').includes('ascending'),
    await cpuHead.getAttribute('class'))
  const ascPlugin = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/plugin', {
    data: {
      op: 'plugin_call',
      params: { id: 'sysinfo-proc', op: 'list', params: { sort: 'cpu', dir: 1, page: 1, page_size: 20 } },
    },
  })).json()
  const cpuVals = (((ascPlugin.data || {}).entries) || []).map((x) => x.cpu_pct)
  h.check('插件进程表按 sort/dir 全量排序', cpuVals.length > 1 && h.sorted(cpuVals, 1), cpuVals.slice(0, 4))

  // 进程信号与电源口令都要 root：非 root 的 agent 必须转给 rtunnel-agent-root，
  // 不能再退回本地（本地 kill 别人的进程是 EPERM、读 /etc/shadow 也是 EPERM）。
  // 测试环境没起 helper，所以这里应该是明确的「辅助进程不可用」，而不是「密码错误」。
  const sigRes = await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/procs/signal',
    { data: { pid: 4242, signal: 18 } })
  const sigJson = await sigRes.json()
  h.check('进程信号由 helper 执行（不是本地 kill）',
    sigJson.ok === false && /辅助(进程|服务)|helper/i.test(sigJson.error || ''), sigJson)

  const powRes = await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/power',
    { data: { action: 'reboot', password: 'x', delay_ms: 0 } })
  const powJson = await powRes.json()
  h.check('电源口令由 helper 校验（不依赖 sudo）',
    powJson.ok === false && /辅助(进程|服务)|helper/i.test(powJson.error || ''), powJson)

  // 接口层再确认一次：整表按 sort/dir 排序，不是只排当前页
  const base = await (await p.request.get(h.A + '/api/v1/agents/' + h.DEV + '/procs?sort=cpu&dir=0')).json()
  h.check('默认 CPU 降序', h.sorted(base.entries.map((x) => x.cpu_pct), -1),
    base.entries.slice(0, 4).map((x) => x.cpu_pct))
  const ascProc = await (await p.request.get(h.A + '/api/v1/agents/' + h.DEV + '/procs?sort=cpu&dir=1')).json()
  h.check('接口按 sort/dir 全量排序',
    h.sorted(ascProc.entries.map((x) => x.cpu_pct), 1), ascProc.entries.slice(0, 4).map((x) => x.cpu_pct))

  // ---- 网络（插件 sysinfo-net：筛选、搜索与排序都在服务端） ----
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) +
    '?tab=plugins&plugin=sysinfo-net', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 30000 })
  await p.waitForTimeout(800)

  const callNet = async (params) => {
    const r = await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/plugin', {
      data: { op: 'plugin_call', params: { id: 'sysinfo-net', op: 'snapshot', params } },
    })
    const j = await r.json()
    // relay 把 plugin_call 的 data 直接透传：j.data 就是插件返回的数据本身
    const d = j && j.data
    return (d && d.data) || d || {}
  }

  // 连接范围：仅监听 / 全部
  const connCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: /^连接$/ }) }).first()
  h.check('连接表有范围筛选', (await connCard.locator('.plg-filter').count()) === 1)
  h.check('筛选默认仅监听', (await connCard.locator('.plg-filter').innerText()).includes('仅监听'),
    await connCard.locator('.plg-filter').innerText())
  h.check('连接表有搜索框', (await connCard.locator('.plg-search').count()) === 1)

  const listenOnly = await callNet({ scope: 'tcp', listen: true, page: 1, page_size: 40 })
  const listenRows = (listenOnly.tcp && listenOnly.tcp.entries) || []
  h.check('仅监听只返回 LISTEN', listenRows.length > 0 && listenRows.every((x) => x.state === 'LISTEN'),
    [...new Set(listenRows.map((x) => x.state))])

  const allTcp = await callNet({ scope: 'tcp', listen: false, page: 1, page_size: 40 })
  h.check('全部模式总数不少于仅监听',
    (allTcp.tcp && allTcp.tcp.matched || 0) >= (listenOnly.tcp && listenOnly.tcp.matched || 0),
    [allTcp.tcp && allTcp.tcp.matched, listenOnly.tcp && listenOnly.tcp.matched])

  // 服务端排序：sort/dir 由插件做，不是只排当前页
  const desc = await callNet({ scope: 'tcp', listen: true, page: 1, page_size: 20, sort: 'local_port', dir: -1 })
  const vd = ((desc.tcp && desc.tcp.entries) || []).map((x) => x.local_port)
  h.check('TCP 本地端口降序', vd.length > 1 && h.sorted(vd, -1), vd.slice(0, 6))
  const asc = await callNet({ scope: 'tcp', listen: true, page: 1, page_size: 20, sort: 'local_port', dir: 1 })
  const va = ((asc.tcp && asc.tcp.entries) || []).map((x) => x.local_port)
  h.check('TCP 本地端口升序', va.length > 1 && h.sorted(va, 1), va.slice(0, 6))

  // 服务端搜索：q 交给插件，翻页后仍然是被过滤过的集合
  const searched = await callNet({ scope: 'unix', page: 1, page_size: 20, q: 'socket' })
  const unixRows = (searched.unix && searched.unix.entries) || []
  h.check('UNIX 搜索命中都在路径里', unixRows.length > 0 &&
    unixRows.every((x) => String(x.path || '').includes('socket')),
    unixRows.slice(0, 3).map((x) => x.path))

  // UI：点表头排序（数据走 WS 通道，只能看结果不能抓 HTTP 请求）：
  // 第一次升序，第二次降序，说明 sort/dir 真的传下去并被插件执行了
  const portTh = connCard.locator('.plg-table thead th', { hasText: '端口' })
  const domPorts = async () => (await connCard.locator('.plg-table tbody tr td:nth-child(2)').allInnerTexts())
    .map((x) => Number(x.trim())).filter((x) => !Number.isNaN(x))
  await portTh.click({ position: { x: 6, y: 8 } })
  await p.waitForTimeout(1200)
  const up = await domPorts()
  h.check('点表头一次按端口升序', up.length > 1 && h.sorted(up, 1), up.slice(0, 6))
  await portTh.click({ position: { x: 6, y: 8 } })
  await p.waitForTimeout(1200)
  const down = await domPorts()
  h.check('再点一次按端口降序', down.length > 1 && h.sorted(down, -1), down.slice(0, 6))
  await h.shot(p, 'net-plugin')

  // ---- 任务列表 ----
  await p.goto(h.A + '/#/tasks')
  await p.waitForSelector('.el-table__body tbody tr', { timeout: 30000 })
  // 任务页已统一到 /api/v1/tasks，排序仍由服务端做（sort/dir 白名单）
  async function sortTasks(label, dir, field) {
    const [resp] = await Promise.all([
      p.waitForResponse((r) => /\/api\/v1\/tasks\?/.test(r.url())
        && r.url().includes('sort=' + field) && r.url().includes('dir=' + dir), { timeout: 30000 }),
      // 精确匹配表头文字：「状态」与「目录 / 状态」都含“状态”，不能子串匹配
      p.locator('.el-table__header th', { hasText: new RegExp('^' + label + '$') })
        .click({ position: { x: 6, y: 8 } }),
    ])
    await p.waitForTimeout(300)
    return resp.json()
  }
  let t = await sortTasks('内容', 1, 'file_name')
  v = t.items.map((x) => x.file_name)
  h.check('任务文件名升序', v.length > 1 && h.sorted(v, 1), v)
  t = await sortTasks('目标', 1, 'target')
  v = t.items.map((x) => x.target)
  h.check('任务目标升序', v.length > 1 && h.sorted(v, 1), v)
  t = await sortTasks('状态', 1, 'status')
  v = t.items.map((x) => x.status)
  h.check('任务状态升序', h.sorted(v, 1), v)

  // ---- OTA 任务表 ----
  await p.goto(h.A + '/#/ota')
  await p.waitForSelector('.el-table__body tbody tr', { timeout: 30000 })
  const [otaResp] = await Promise.all([
    p.waitForResponse((r) => /\/distributions\?/.test(r.url())
      && r.url().includes('kind=ota') && r.url().includes('sort=target_version'), { timeout: 30000 }),
    p.locator('.el-table__header th', { hasText: '目标版本' }).click({ position: { x: 6, y: 8 } }),
  ])
  await p.waitForTimeout(300)
  const ota = await otaResp.json()
  const versions = ota.items.map((x) => x.target_version)
  h.check('OTA 目标版本升序', versions.length > 1 && h.sorted(versions, 1), versions)

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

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

  // ---- 网络 ----
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '网络' }).click()
  await p.waitForSelector('.net-tabs', { timeout: 25000 })

  async function sortNet(label, dir) {
    const [resp] = await Promise.all([
      p.waitForResponse((r) => /\/net\?/.test(r.url()) && r.url().includes('dir=' + dir), { timeout: 30000 }),
      p.locator('.net-table .el-table__header th', { hasText: label }).click({ position: { x: 6, y: 8 } }),
    ])
    await p.waitForTimeout(300)
    return resp.json()
  }

  await p.locator('.net-tabs .el-tabs__item', { hasText: 'TCP' }).click()
  await p.waitForSelector('.net-table .el-table__body tbody tr', { timeout: 30000 })
  await h.shot(p, 'net-tcp')
  h.check('网络页有汇总与搜索', (await p.locator('.net-bar').innerText()).includes('监听'),
    await p.locator('.net-bar').innerText())
  let j2 = await sortNet('本地端口', -1)
  let v = (j2.tcp.entries || []).map((x) => x.local_port)
  h.check('TCP 本地端口默认降序', v.length > 1 && h.sorted(v, -1), v.slice(0, 6))
  j2 = await sortNet('本地端口', 1)
  v = (j2.tcp.entries || []).map((x) => x.local_port)
  h.check('再点本地端口升序', h.sorted(v, 1), v.slice(0, 6))

  await p.locator('.net-tabs .el-tabs__item', { hasText: 'UNIX' }).click()
  await p.waitForSelector('.net-table .el-table__body tbody tr', { timeout: 30000 })
  j2 = await sortNet('路径', 1)
  v = (j2.unix.entries || []).map((x) => x.path || '')
  h.check('UNIX 路径升序', v.length > 1 && h.sorted(v, 1), v.slice(0, 4))

  await p.locator('.net-tabs .el-tabs__item', { hasText: 'IPC' }).click()
  await p.waitForSelector('.net-table .el-table__body tbody tr', { timeout: 45000 })
  j2 = await sortNet('ID', -1)
  v = (j2.ipc.shm || []).map((x) => Number(x.id))
  h.check('IPC ID 默认降序', v.length > 1 && h.sorted(v, -1), v.slice(0, 6))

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

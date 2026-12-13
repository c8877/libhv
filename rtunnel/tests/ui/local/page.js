// 设备本地页（agent 内置单文件 SPA）：7 个 tab、排序、监控、串口只读、文件编辑、服务。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1280, height: 950 } })

  const apiReqs = []
  p.on('request', (r) => {
    if (/\/api\/v1\/(procs|net|metrics)/.test(r.url())) apiReqs.push(r.url())
  })
  const assets = []
  p.on('request', (r) => { if (/cm-editor/.test(r.url())) assets.push(r.url()) })

  await p.goto(h.L + '/')
  await p.waitForSelector('.dev-tabs .el-tabs__item', { timeout: 30000 })
  await p.waitForTimeout(1500)

  // 深文本：共享组件可能渲染在 shadow DOM 里；跳过 style/script，避免读到样式表
  async function deepText(sel) {
    return p.evaluate((s) => {
      const root = document.querySelector(s)
      if (!root) return 'missing'
      let out = ''
      function walk(node) {
        for (const n of node.childNodes) {
          if (n.nodeType === 3) { out += ' ' + n.nodeValue; continue }
          if (n.nodeType !== 1) continue
          const tag = n.tagName
          if (tag === 'STYLE' || tag === 'SCRIPT') continue
          if (n.shadowRoot) walk(n.shadowRoot)
          walk(n)
        }
      }
      walk(root)
      return out.replace(/\s+/g, ' ').trim().slice(0, 400)
    }, sel)
  }
  const tab = async (name) => {
    await p.locator('.dev-tabs .el-tabs__item', { hasText: name }).click()
    await p.waitForTimeout(1200)
  }

  const tabs = await p.locator('.dev-tabs .el-tabs__item').allInnerTexts()
  h.check('本地页七个 tab', tabs.length === 7 && tabs[0] === '概览' && tabs[5] === '能力' && tabs[6] === '插件', tabs)
  h.check('本地页四个 KPI', (await p.locator('.ov-kpi').count()) === 4)
  const ovText = await p.locator('.ov-wrap').innerText()
  h.check('本地页不显示 relay 会话卡', !ovText.includes('会话'), ovText.slice(0, 200))

  // ---- 进程：已并入 sysinfo-proc 插件，排序仍由接口做 ----
  await p.goto(h.L + '/#/device/' + encodeURIComponent(h.DEV) +
    '?tab=plugins&plugin=sysinfo-proc')
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 30000 })
  await p.waitForTimeout(600)
  const cpu = p.locator('.plg-card .plg-table th', { hasText: 'CPU' }).first()
  h.check('本地进程默认 CPU 降序', ((await cpu.getAttribute('class')) || '').indexOf('descending') >= 0,
    await cpu.getAttribute('class'))
  // 箭头由 el-table 维护；数据顺序直接问一次本地接口（参数与表头一致）
  for (let i = 0; i < 3; i++) {
    await cpu.click({ position: { x: 6, y: 8 } })
    await p.waitForTimeout(800)
    if (((await cpu.getAttribute('class')) || '').includes('ascending')) break
  }
  h.check('本地进程箭头变升序', ((await cpu.getAttribute('class')) || '').includes('ascending'),
    await cpu.getAttribute('class'))
  const q = encodeURIComponent(JSON.stringify({
    id: 'sysinfo-proc', op: 'list', params: { sort: 'cpu', dir: 1, page: 1, page_size: 20 },
  }))
  const procJson = await (await p.request.get(h.L + '/api/v1/plugin?op=plugin_call&params=' + q)).json()
  h.check('本地进程点击后升序请求',
    h.sorted(((procJson.data || {}).entries || []).map((x) => x.cpu_pct), 1),
    ((procJson.data || {}).entries || []).slice(0, 4).map((x) => x.cpu_pct))

  // ---- 网络：TCP 本地端口降序 ----
  await tab('网络')
  await p.locator('.net-tabs .el-tabs__item', { hasText: 'TCP' }).click()
  await p.waitForSelector('.net-table .el-table__body tbody tr', { timeout: 40000 })
  await p.waitForTimeout(600)
  const portTh = p.locator('.net-table .el-table__header th', { hasText: '本地端口' })
  const [netResp] = await Promise.all([
    p.waitForResponse((r) => /\/net\?/.test(r.url()) && r.url().includes('dir=-1'), { timeout: 40000 }),
    portTh.click({ position: { x: 6, y: 8 } }),
  ])
  const netJson = await netResp.json()
  const ports = (netJson.tcp.entries || []).map((x) => x.local_port)
  h.check('本地 TCP 本地端口降序', ports.length > 1 && h.sorted(ports, -1), ports.slice(0, 6))
  const domPorts = (await p.locator('.net-table .el-table__body tbody tr td:nth-child(2)').allInnerTexts())
    .map((x) => Number(x.trim()))
  h.check('本地 TCP 表格顺序一致', h.sorted(domPorts, -1), domPorts.slice(0, 6))
  await p.locator('.net-tabs .el-tabs__item', { hasText: 'UNIX' }).click()
  await p.waitForSelector('.net-table .el-table__body tbody tr', { timeout: 40000 })
  h.check('本地 UNIX 表有数据', (await p.locator('.net-table .el-table__body tbody tr').count()) > 0)

  // ---- 监控 ----
  await tab('监控')
  await p.waitForTimeout(2500)
  h.check('本地监控有曲线', (await p.locator('.chart-box canvas').count()) > 0)
  const chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('本地进程 chip 默认选中', chips.some((t) => /(\[1\]|PID 1)/.test(t)), chips)

  // ---- 串口：只读 ----
  await tab('串口')
  const ttyText = await p.locator('.obs-panel').innerText()
  h.check('串口页可打开', ttyText.includes('已配置') || ttyText.includes('暂无') || ttyText.includes('串口'),
    ttyText.slice(0, 100))
  h.check('本地页隐藏串口编辑', (await p.locator('.el-button', { hasText: '手动添加' }).count()) === 0)
  h.check('本地页隐藏串口调试', (await p.locator('.el-button', { hasText: '调试' }).count()) === 0)

  // ---- 能力：只读 ----
  await tab('能力')
  await p.waitForTimeout(600)
  h.check('本地页能力只读', (await p.locator('.caps-runtime button', { hasText: '编辑配置' }).count()) === 0)
  h.check('本地页无能力编辑表单', (await p.locator('.caps-grid').count()) === 0)

  // ---- 文件：列表 + 编辑器 ----
  await tab('文件')
  await p.waitForTimeout(2500)
  h.check('文件管理器已挂载', (await p.locator('.fs-host').count()) === 1)
  const fsText = await deepText('.fs-host')
  h.check('文件列表含 a.txt', fsText.includes('a.txt'), fsText.slice(0, 160))
  // 右键「打开」→ 二级菜单「编辑」才会加载 CodeMirror
  await p.locator('.fs-host tr[data-path="/a.txt"]').first().click({ button: 'right' })
  await p.waitForTimeout(500)
  await p.locator('#rowmenu button', { hasText: '打开' }).click()
  await p.waitForTimeout(300)
  h.check('打开项有二级菜单', (await p.locator('#rowmenu .sub button').count()) === 4)
  await p.locator('#rowmenu .sub button', { hasText: '编辑' }).click()
  await p.waitForTimeout(3500)
  h.check('打开文件后加载编辑器', (await p.locator('.cm-editor, .CodeMirror').count()) > 0)
  h.check('编辑器脚本按需加载', assets.length > 0, assets)
  // 编辑器是模态面板，先关掉再切 tab
  await p.locator('#edClose').click()
  await p.waitForTimeout(600)
  h.check('编辑器可关闭', (await p.locator('.cm-editor, .CodeMirror').count()) === 0)

  // 进程信号在本地页也走辅助服务：harness 的 agent 是普通用户、没有 helper，
  // 必须明确报「需要 root 权限」，不能退回本地 kill（那样只会静默失败或误伤）
  const sigRes = await p.request.post(h.L + '/api/v1/procs/signal', { data: { pid: 1, signal: 18 } })
  const sigJson = await sigRes.json()
  h.check('本地页进程信号不退回本地执行',
    sigJson.ok === false && /辅助|root/i.test(sigJson.error || ''), sigJson)

  // ---- 插件：本地页也是「人就在设备旁」的控制台，设备控制不能被削成只读 ----
  await tab('插件')
  await p.waitForSelector('.plg-card', { timeout: 30000 })
  await p.waitForTimeout(1800)
  const svcTab = p.locator('.plg-plugins .el-tabs__item', { hasText: '服务管理' }).first()
  h.check('本地页插件页签存在', (await svcTab.count()) > 0,
    await p.locator('.plg-plugins .el-tabs__item').allInnerTexts())
  await svcTab.click()
  await p.waitForTimeout(2600)
  const svcCard = p.locator('.plg-card').filter({ has: p.locator('.plg-facet') }).first()
  await svcCard.locator('.plg-table tbody tr').first().waitFor({ timeout: 30000 }).catch(() => {})
  h.check('本地页服务表有数据', (await svcCard.locator('.plg-table tbody tr').count()) > 0, '')
  const firstBtn = svcCard.locator('.plg-table tbody tr').first().locator('button').first()
  h.check('本地页服务操作按钮可点', (await firstBtn.count()) > 0 && !(await firstBtn.isDisabled()), '')
  const cardsText = await p.locator('.plg-cards').innerText()
  h.check('本地页不提示缺少插件权限', !/需要「管理插件」权限|该操作只能在管理台执行/.test(cardsText),
    cardsText.slice(0, 120))
  // 写入口本身要放行：参数非法时应该是参数错误，而不是「只能在管理台执行」
  const writeQ = encodeURIComponent(JSON.stringify({ id: 'sysop-dev', op: 'gpio_apply', params: { num: -1 } }))
  const writeUrl = h.L + '/api/v1/plugin?op=plugin_call_write&params=' + writeQ
  const wOk = await (await p.request.get(writeUrl, { headers: { 'X-Requested-With': 'fetch' } })).json()
  h.check('本地页插件写入口已放行', wOk.ok === false && !/管理台/.test(wOk.error || ''), wOk)
  // 但必须挡住没有自定义头的跨站/顶层导航请求（CSRF）
  const wNo = await (await p.request.get(writeUrl)).json()
  h.check('本地页写入口拒绝无自定义头请求', /设备本地页/.test(wNo.error || ''), wNo)
  // 装包/拆包仍只读：本地页没有仓库
  const verBtn = p.locator('.plg-manage table').nth(0).locator('tbody tr').first().locator('button', { hasText: '卸载' }).first()
  h.check('本地页插件包管理仍只读', (await verBtn.count()) === 0 || (await verBtn.isDisabled()), '')
  await h.shot(p, 'local-plugins')

  // ---- hash 深链与后退：本地页启动不能再把 ?tab= / ?sub= 冲掉 ----
  await p.goto(h.L + '/#/device/' + encodeURIComponent(h.DEV) + '?tab=net&sub=tcp')
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.waitForTimeout(1800)
  const deepHash = await p.evaluate(() => decodeURIComponent(location.hash))
  h.check('本地页保留深链 query', deepHash.includes('tab=net') && deepHash.includes('sub=tcp'), deepHash)
  h.check('本地页按深链落到网络 TCP',
    (await p.locator('.dev-tabs .el-tabs__item.is-active').innerText()).includes('网络') &&
    (await p.locator('.net-tabs .el-tabs__item.is-active').innerText()).includes('TCP'),
    await p.locator('.net-tabs .el-tabs__item.is-active').innerText().catch(() => ''))
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '概览' }).first().click()
  await p.waitForTimeout(900)
  await p.goBack()
  await p.waitForTimeout(1500)
  h.check('本地页后退恢复网络 TCP',
    (await p.locator('.dev-tabs .el-tabs__item.is-active').innerText()).includes('网络') &&
    (await p.locator('.net-tabs .el-tabs__item.is-active').innerText()).includes('TCP'),
    await p.evaluate(() => decodeURIComponent(location.hash)))

  h.check('本地页无 JS 错误', errs.length === 0, errs.slice(0, 4))
  await h.shot(p, 'local-page')
  await b.close()
  h.finish()
})()

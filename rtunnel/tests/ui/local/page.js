// 设备本地页（agent 内置单文件 SPA）：4 个 tab、排序、插件监控、文件编辑、服务。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1280, height: 950 } })

  const apiReqs = []
  p.on('request', (r) => {
    if (/\/api\/v1\/(procs|net|plugin)/.test(r.url())) apiReqs.push(r.url())
  })
  const assets = []
  p.on('request', (r) => { if (/cm-editor/.test(r.url())) assets.push(r.url()) })

  await p.goto(h.L + '/?token=' + h.LTOK)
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
  h.check('本地页四个 tab', tabs.length === 4 && tabs[0] === '概览' && tabs[2] === '能力' && tabs[3] === '插件' && !tabs.includes('串口'), tabs)
  h.check('本地页四个 KPI', (await p.locator('.ov-kpi').count()) === 4)
  const ovText = await p.locator('.ov-wrap').innerText()
  h.check('本地页不显示 relay 会话卡', !ovText.includes('会话'), ovText.slice(0, 200))

  // ---- 进程：已并入 sysinfo-proc 插件，排序仍由接口做 ----
  await p.goto(h.L + '/?token=' + h.LTOK + '#/device/' + encodeURIComponent(h.DEV) +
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

  // ---- 网络：连接表在插件里，排序由插件按 sort/dir 做 ----
  await p.goto(h.L + '/?token=' + h.LTOK + '#/device/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-net',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 40000 })
  await p.waitForTimeout(800)
  const connCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: /^连接$/ }) }).first()
  const portTh = connCard.locator('.plg-table thead th', { hasText: '端口' })
  const domPorts = async () => (await connCard.locator('.plg-table tbody tr td:nth-child(2)').allInnerTexts())
    .map((x) => Number(x.trim())).filter((x) => !Number.isNaN(x))
  await portTh.click({ position: { x: 6, y: 8 } })
  await p.waitForTimeout(1200)
  const up = await domPorts()
  h.check('本地点表头一次升序', up.length > 1 && h.sorted(up, 1), up.slice(0, 6))
  await portTh.click({ position: { x: 6, y: 8 } })
  await p.waitForTimeout(1200)
  const down = await domPorts()
  h.check('本地点表头再点降序', down.length > 1 && h.sorted(down, -1), down.slice(0, 6))

  const q2 = encodeURIComponent(JSON.stringify({
    id: 'sysinfo-net', op: 'snapshot', params: { scope: 'tcp', listen: true, sort: 'local_port', dir: -1, page: 1, page_size: 20 },
  }))
  const netJson = await (await p.request.get(h.L + '/api/v1/plugin?op=plugin_call&params=' + q2)).json()
  const nd = (netJson && (netJson.data || {})) || {}
  const ports = ((nd.data || nd).tcp || {}).entries || []
  h.check('本地 TCP 本地端口降序（接口层）',
    ports.length > 1 && h.sorted(ports.map((x) => x.local_port), -1),
    ports.slice(0, 4).map((x) => x.local_port))
  h.check('本地连接表有行', (await connCard.locator('.plg-table tbody tr').count()) > 0)

  // ---- 监控（sysinfo-metrics 插件） ----
  await p.goto(h.L + '/?token=' + h.LTOK + '#/device/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-metrics')
  await p.waitForSelector('.series-select', { timeout: 30000 })
  await p.waitForTimeout(2500)
  h.check('本地监控有曲线', (await p.locator('.chart-box canvas').count()) > 0)
  const chips = await p.locator('.series-select .el-tag').allInnerTexts()
  h.check('本地进程 chip 默认选中', chips.some((t) => /(\[1\]|PID 1)/.test(t)), chips)

  // ---- 能力：只读 ----
  await tab('能力')
  await p.waitForTimeout(600)
  h.check('本地页能力只读', (await p.locator('.caps-cap.clickable').count()) === 0)
  h.check('本地页无能力编辑表单', (await p.locator('.caps-grid').count()) === 0)
  await p.locator('.caps-cap').first().click()
  await p.waitForTimeout(400)
  h.check('本地页点击能力列表不打开配置抽屉', (await p.locator('.el-drawer :visible').count()) === 0)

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
  // 编辑器是 Element 弹层（Vue 组件），先关掉再切 tab
  h.check('编辑器用 el-dialog', (await p.locator('.fs-editor-dialog').count()) === 1)
  await p.locator('.fs-editor-dialog .el-dialog__headerbtn').click()
  await p.waitForTimeout(800)
  h.check('编辑器可关闭', (await p.locator('.cm-editor, .CodeMirror').count()) === 0)

  // 进程信号在本地页也走辅助服务：harness 的 agent 是普通用户、没有 helper，
  // 必须明确报「需要 root 权限」，不能退回本地 kill（那样只会静默失败或误伤）
  const sigRes = await p.request.post(h.L + '/api/v1/procs/signal', {
    data: { pid: 1, signal: 18 }, headers: { 'X-Rtunnel-Token': h.LTOK },
  })
  const sigJson = await sigRes.json()
  h.check('本地页进程信号不退回本地执行',
    sigJson.ok === false && /辅助|root/i.test(sigJson.error || ''), sigJson)

  // ---- 插件：本地页也是「人就在设备旁」的控制台，设备控制不能被削成只读 ----
  await tab('插件')
  await p.waitForSelector('.plg-card', { timeout: 30000 })
  await p.waitForTimeout(1800)
  const svcTab = p.locator('#tab-sysop-svc')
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
  const wOk = await (await p.request.get(writeUrl, {
    headers: { 'X-Requested-With': 'fetch', 'X-Rtunnel-Token': h.LTOK },
  })).json()
  h.check('本地页插件写入口已放行', wOk.ok === false && !/管理台/.test(wOk.error || ''), wOk)
  // 但必须挡住没有自定义头的跨站/顶层导航请求（CSRF）
  const wNo = await (await p.request.get(writeUrl)).json()
  h.check('本地页写入口拒绝无自定义头请求', /设备本地页/.test(wNo.error || ''), wNo)
  const wNoTok = await (await p.request.get(writeUrl, { headers: { 'X-Requested-With': 'fetch' } })).json()
  h.check('本地页写入口拒绝无令牌请求', /需要令牌/.test(wNoTok.error || ''), wNoTok)
  const sigNoTok = await (await p.request.post(h.L + '/api/v1/procs/signal', { data: { pid: 1, signal: 18 } })).json()
  h.check('本地页进程信号拒绝无令牌请求', /需要令牌/.test(sigNoTok.error || ''), sigNoTok)
  // 装包/拆包仍只读：本地页没有仓库
  const verBtn = p.locator('.plg-manage table').nth(0).locator('tbody tr').first().locator('button', { hasText: '卸载' }).first()
  h.check('本地页插件包管理仍只读', (await verBtn.count()) === 0 || (await verBtn.isDisabled()), '')
  await h.shot(p, 'local-plugins')

  // ---- hash 深链与后退：本地页启动不能再把 ?tab= / ?plugin= 冲掉 ----
  await p.goto(h.L + '/?token=' + h.LTOK + '#/device/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-net')
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.waitForTimeout(1800)
  const deepHash = await p.evaluate(() => decodeURIComponent(location.hash))
  h.check('本地页保留深链 query',
    deepHash.includes('tab=plugins') && deepHash.includes('plugin=sysinfo-net'), deepHash)
  h.check('本地页按深链落到网络',
    (await p.locator('.dev-tabs .el-tabs__item.is-active').innerText()).includes('插件') &&
    (await p.locator('.plg-plugins .el-tabs__item.is-active').innerText()).includes('网络'),
    await p.locator('.plg-plugins .el-tabs__item.is-active').innerText().catch(() => ''))
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '概览' }).first().click()
  await p.waitForTimeout(900)
  await p.goBack()
  await p.waitForTimeout(1500)
  h.check('本地页后退恢复网络',
    (await p.locator('.dev-tabs .el-tabs__item.is-active').innerText()).includes('插件') &&
    (await p.locator('.plg-plugins .el-tabs__item.is-active').innerText()).includes('网络'),
    await p.evaluate(() => decodeURIComponent(location.hash)))

  h.check('本地页无 JS 错误', errs.length === 0, errs.slice(0, 4))
  await h.shot(p, 'local-page')
  await b.close()
  h.finish()
})()

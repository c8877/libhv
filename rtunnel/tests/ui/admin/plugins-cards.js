// 插件界面巡检：11 个插件、26 个分组逐个点开，确认每张卡片都真的有内容、
// 参数确实传到了插件（分页/排序/诊断/Ping/校验），避免「界面在但点不动」。
// 需要 root 辅助服务的分组（防火墙、GPIO）在测试环境只能看到权限提示，
// 这里只要求结构渲染出来，不把 root 缺失算成界面失败。
const h = require('../lib/harness')

// plugin → [分组, ...]；顺序按页面上的页签顺序
const GROUPS = [
  ['sysop-host', '主机与系统', ['设备', '系统']],
  ['sysop-proc', '诊断与跟踪', ['诊断']],
  ['sysop-svc', '服务管理', ['服务']],
  ['sysop-sec', '安全与账号', ['防火墙', '账号']],
  ['sysop-net', '网络管理', ['地址与路由', '连通性', '配置与回滚']],
  ['sysop-dev', '外设', ['USB', 'GPIO', 'Wi-Fi', '4G', '蓝牙', 'I2C', 'SPI', '串口']],
  ['sysinfo-proc', '进程快照', ['进程']],
  ['sysinfo-net', '网络快照', ['连接']],
  ['sysinfo-storage', '分区目录统计', ['统计']],
  ['lan-scan', '局域网发现', ['发现']],
  ['lan-nmap', '局域网 nmap', ['主机发现', '端口扫描', '服务识别', '系统识别', '脚本扫描', '综合扫描', '自定义']],
]
const ROOT_ONLY = new Set(['sysop-sec/防火墙', 'sysop-dev/GPIO'])

function cardInfo(p) {
  return p.locator('.plg-card').evaluateAll((els) => els.map((el) => {
    const title = (el.querySelector('.plg-card-t') || {}).textContent || ''
    return {
      title: title.trim(),
      rows: el.querySelectorAll('.plg-table tbody tr').length,
      inputs: el.querySelectorAll('input, textarea, .plg-actions button').length,
      alert: (el.querySelector('.el-alert__title') || {}).textContent || '',
      text: (el.innerText || '').replace(/\s+/g, ' ').trim(),
    }
  }))
}

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.waitForTimeout(1200)

  for (const [id, name, groups] of GROUPS) {
    const tab = p.locator('.plg-plugins .el-tabs__item', { hasText: name }).first()
    const exists = await tab.count()
    h.check(id + ' 页签存在', exists > 0, name)
    if (!exists) continue
    await tab.click()
    await p.waitForSelector('.plg-card', { timeout: 20000 }).catch(() => {})
    await p.waitForTimeout(900)

    for (const g of groups) {
      const gt = p.locator('.plg-cats .el-check-tag', { hasText: g }).first()
      if (await gt.count()) { await gt.click(); await p.waitForTimeout(700) }
      await p.waitForTimeout(900)

      const cards = await cardInfo(p)
      const rootOnly = ROOT_ONLY.has(id + '/' + g)
      h.check(`${id}/${g} 至少一张卡片`, cards.length > 0, cards.map((c) => c.title))

      const empty = cards.filter((c) => {
        if (c.alert) return rootOnly ? false : true
        return c.rows === 0 && c.inputs === 0 && c.text.length <= c.title.length + 8
      })
      h.check(`${id}/${g} 卡片都有内容`, empty.length === 0, empty.map((c) => c.title))

      const badAlert = cards.filter((c) => c.alert && !(rootOnly && /root 权限|root 辅助/.test(c.alert)))
      h.check(`${id}/${g} 没有意外报错`, badAlert.length === 0, badAlert.map((c) => c.title + ': ' + c.alert))
    }
  }

  // ---- 进程快照：分页与排序要把参数传给插件（此前平铺参数会被静默丢弃）
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-proc',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-table tbody tr', { timeout: 30000 })
  await p.waitForTimeout(1200)
  const pager = (await p.locator('.plg-pager').innerText()).replace(/\s+/g, ' ')
  const total = Number((pager.match(/共\s*(\d+)\s*条/) || [])[1] || 0)
  h.check('进程表显示全量总数', total > 20, pager)
  const firstRow = async () => (await p.locator('.plg-card .plg-table tbody tr').first().innerText()).replace(/\s+/g, '|')
  const r1 = await firstRow()
  await p.locator('.plg-pager .el-pager li', { hasText: '2' }).first().click()
  await p.waitForTimeout(1200)
  const r2 = await firstRow()
  h.check('进程表翻页生效', r1 !== r2, r1 + ' -> ' + r2)
  await p.locator('.plg-card .plg-table th', { hasText: '内存' }).first().click()
  await p.waitForTimeout(1000)
  await p.locator('.plg-card .plg-table th', { hasText: '内存' }).first().click()
  await p.waitForTimeout(1200)
  h.check('进程表按内存排序生效', (await firstRow()) !== r2, await firstRow())

  // ---- 网络快照：只列监听端口（load_params 里的 listen 必须到插件）
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '网络快照' }).click()
  // 连接表默认是 TCP 变体（listen=true），切到 UDP/UNIX 才会换 scope。
  // 必须等这张卡自己出行：上一个插件的表格还在 DOM 里（只是隐藏），
  // 全局等 .plg-table 会命中隐藏行然后一直超时。
  // 「连接统计」也含“连接”两个字，用分段控件定位那张表卡
  const tcpCard = p.locator('.plg-card').filter({ has: p.locator('.el-segmented') }).first()
  await tcpCard.locator('.plg-table tbody tr').first().waitFor({ timeout: 25000 })
  await p.waitForTimeout(800)
  const states = (await tcpCard.locator('.plg-table tbody tr td:nth-child(3)').allInnerTexts()).map((x) => x.trim())
  h.check('网络表只看 LISTEN', states.length > 0 && states.every((x) => x === 'LISTEN'), states.slice(0, 3))
  const hooked = (await tcpCard.locator('.plg-table th').allInnerTexts())
  h.check('网络表隐藏整列为空的进程/PID', !hooked.includes('进程') && !hooked.includes('PID'), hooked)
  // 切到 UDP：标题不变，列换成 UDP 那套（有远端地址、没有 inode）
  await tcpCard.locator('.el-segmented__item', { hasText: 'UDP' }).first().click()
  await p.waitForTimeout(1500)
  const udpHeads = (await tcpCard.locator('.plg-table th').allInnerTexts()).map((x) => x.trim())
  h.check('切到 UDP 换成 UDP 列', udpHeads.includes('远端地址') && !udpHeads.includes('inode'), udpHeads)
  await tcpCard.locator('.el-segmented__item', { hasText: 'TCP' }).first().click()
  await p.waitForTimeout(1200)

  // ---- 诊断：默认系统概览，执行后结果内嵌在表单下
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '诊断与跟踪' }).click()
  await p.waitForTimeout(1200)
  // 只剩一个分组时页面不显示分组胶囊，直接就是诊断表单
  const diagCat = p.locator('.plg-cats .el-check-tag', { hasText: '诊断' }).first()
  if (await diagCat.count()) await diagCat.click()
  await p.waitForSelector('.plg-form', { timeout: 20000 })
  await p.waitForTimeout(1000)
  h.check('诊断项默认系统概览',
    /系统概览/.test(await p.locator('.plg-form .el-select__wrapper').first().innerText()), '')
  await p.locator('.plg-form button', { hasText: '执行' }).first().click()
  await p.waitForTimeout(2500)
  const diag = (await p.locator('.plg-result .plg-pre').innerText().catch(() => '')).replace(/\s+/g, ' ')
  h.check('诊断结果内嵌显示', diag.length > 30, diag.slice(0, 60))

  // ---- Ping：结果内嵌 + 必填校验在表单项上
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '网络管理' }).click()
  await p.locator('.plg-cats .el-check-tag', { hasText: '连通性' }).click()
  await p.waitForSelector('.plg-form', { timeout: 20000 })
  await p.waitForTimeout(700)
  await p.locator('.plg-form input').first().fill('127.0.0.1')
  await p.locator('.plg-form button', { hasText: '开始' }).click()
  await p.waitForTimeout(4000)
  const ping = (await p.locator('.plg-result .plg-pre').innerText().catch(() => '')).replace(/\s+/g, ' ')
  h.check('Ping 结果内嵌显示', /packet loss|bytes from/.test(ping), ping.slice(0, 60))
  await p.locator('.plg-form input').first().fill('')
  await p.locator('.plg-form button', { hasText: '开始' }).click()
  await p.waitForTimeout(600)
  const verr = (await p.locator('.plg-form .el-form-item__error').allInnerTexts()).join(' ')
  h.check('必填为空有行内校验', /不能为空/.test(verr), verr)

  // ---- 主机名表单预填当前值
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '主机与系统' }).click()
  await p.waitForTimeout(1200)
  const kv = (await p.locator('.plg-kv').first().innerText()).replace(/\s+/g, ' ')
  const host = (kv.match(/主机名\s+(\S+)/) || [])[1]
  const pre = await p.locator('.plg-form').first().locator('input').first().inputValue()
  h.check('修改主机名预填当前值', host && pre === host, pre + ' vs ' + host)

  // ---- 账号表：状态未知时不显示空的操作列，并给出原因
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '安全与账号' }).click()
  await p.locator('.plg-cats .el-check-tag', { hasText: '账号' }).click()
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 20000 })
  await p.waitForTimeout(900)
  const userText = await p.locator('.plg-view').innerText()
  h.check('账号页说明锁定状态来源', /shadow|root 辅助服务/.test(userText), userText.slice(0, 100))
  const unknown = await p.locator('.plg-card .plg-table tbody tr td:nth-child(4)').first().innerText()
  if (unknown.trim() === '未知') {
    // 状态未知时锁定/解锁不该出现；「操作」列可以留，但只能有标注入口
    const rowBtns = (await p.locator('.plg-card .plg-table tbody tr').first().locator('button').allInnerTexts())
      .map((x) => x.trim()).filter(Boolean)
    h.check('状态未知时只留标注入口', rowBtns.every((x) => x.includes('标注')),
      rowBtns.join(',') || '无按钮')
  } else {
    h.skip('状态未知时只留标注入口', '当前环境能读到 shadow')
  }

  // ---- 插件说明抽屉、插件管理表、管理台写按钮
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '主机与系统' }).click()
  await p.waitForTimeout(900)
  await p.locator('.plg-meta button', { hasText: '说明' }).click()
  const docDrawer = p.locator('.el-drawer', { hasText: '说明 ·' })
  await docDrawer.waitFor({ state: 'visible', timeout: 10000 })
  // 说明正文是打开抽屉后才去设备取的 markdown（relay → agent 一次往返），
  // 全量跑时前面几十套用例刚结束、设备侧还在回收连接，10s 不够。
  await p.waitForFunction(() => {
    const d = Array.from(document.querySelectorAll('.el-drawer')).find((x) => x.innerText.includes('说明 ·'))
    return !!d && d.innerText.length > 100
  }, null, { timeout: 30000 }).catch(() => {})
  // 说明正文来自设备上的 README：如果前面某套用例把仓库里的测试版本装到了
  // 这台设备，正文就是那个版本的短说明（用例之间共用同一台 agent）。
  // 这里只钉「抽屉不是空的」：渲染出 markdown，或者明确说没有文档。
  const mdBody = p.locator('.el-drawer:visible .md-body')
  const drawerText = await docDrawer.innerText()
  const hasMd = (await mdBody.count()) === 1
  h.check('插件说明抽屉可打开',
    /说明 ·/.test(drawerText) &&
      (hasMd ? drawerText.length > 20 : /没有提供说明文档/.test(drawerText)),
    drawerText.slice(0, 60))
  h.check('meta 行展示开机自启状态',
    (await p.locator('.plg-meta .el-tag', { hasText: '自启' }).count()) === 1, '')
  await p.keyboard.press('Escape')
  await p.waitForTimeout(500)

  h.check('管理台写表单按钮可用',
    await p.locator('.plg-form button', { hasText: '保存' }).first().isEnabled(), '')

  await p.locator('.plg-manage .el-collapse-item__header').click()
  await p.waitForTimeout(600)
  const manageRows = await p.locator('.plg-manage .el-table tbody tr').count()
  h.check('插件管理表列出全部插件', manageRows >= 9, manageRows)
  h.check('每个插件有开机自启开关',
    (await p.locator('.plg-manage .el-table tbody .el-switch').count()) >= 9, '')

  h.check('插件界面无 JS 错误', errs.length === 0, errs.slice(0, 2))

  await b.close()
  h.finish()
})()

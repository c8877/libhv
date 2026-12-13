// 卡片网格与分组胶囊的视觉检查（截图为主，断言只挡住明显回归）
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const open = async (id, waitText) => {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=' + id,
      { waitUntil: 'domcontentloaded' })
    await p.waitForSelector('.plg-cards .plg-card', { timeout: 30000 })
    if (waitText) await p.waitForTimeout(waitText)
  }

  // 主机与系统：kv + 单字段表单应并排
  await open('sysop-host', 2500)
  const hostCols = await p.$$eval('.plg-cards > .plg-card', (els) => els.map((e) => ({
    id: e.querySelector('.plg-card-t')?.innerText || '',
    w: Math.round(e.getBoundingClientRect().width),
  })))
  h.check('宽屏卡片分两列', hostCols.filter((x) => x.w < 700).length >= 2, hostCols)
  await h.shot(p, 'grid-host')

  // 网络快照：8 张表都是整行
  await open('sysinfo-net', 3000)
  const netCols = await p.$$eval('.plg-cards > .plg-card', (els) => els.map((e) => Math.round(e.getBoundingClientRect().width)))
  h.check('表格卡片整行', netCols.every((w) => w > 700), netCols)
  await h.shot(p, 'grid-net')

  // RTC：kv 与动作按钮并排（RTC 已并进「系统」分组，按标题取这两张卡）
  await open('sysop-host', 1500)
  await p.locator('.plg-cats .el-check-tag', { hasText: '系统' }).first().click()
  await p.waitForTimeout(1500)
  const rtcW = await p.$$eval('.plg-cards > .plg-card', (els) => els
    .filter((e) => /RTC 状态|时钟同步/.test((e.querySelector('.plg-card-t') || {}).innerText || ''))
    .map((e) => Math.round(e.getBoundingClientRect().width)))
  h.check('RTC 键值与动作并排', rtcW.length === 2 && rtcW.every((w) => w < 700), rtcW)
  await h.shot(p, 'grid-rtc')

  // 表格必须铺满卡片：列宽固定 + 无弹性列时 Element 会留一大块空白（USB 只有 5 列）
  await open('sysop-dev', 1800)
  await p.locator('.plg-cats .el-check-tag', { hasText: 'USB' }).first().click()
  await p.waitForTimeout(1600)
  const usbW = await p.$$eval('.plg-card', (els) => els.map(e => ({
    card: Math.round(e.getBoundingClientRect().width),
    table: Math.round((e.querySelector('.plg-table') || e).getBoundingClientRect().width),
  })))
  h.check('USB 表格铺满卡片', usbW.length > 0 && usbW.every((x) => x.table >= x.card - 30), usbW)
  await h.shot(p, 'flex-usb')

  await open('sysop-net', 2200)
  const netW = await p.$$eval('.plg-card .plg-table', els => els.map(e => Math.round(e.getBoundingClientRect().width)))
  const netC = await p.$$eval('.plg-cards > .plg-card', els => els.map(e => Math.round(e.getBoundingClientRect().width)))
  h.check('网络表铺满卡片', netW.length > 0 && netW.every((w, i) => !netC[i] || w >= netC[i] - 30), { netW, netC })
  await h.shot(p, 'flex-net')

  // 外设 GPIO：表格整行 + 两张表单并排
  await open('sysop-dev', 2000)
  await p.locator('.plg-cats .el-check-tag', { hasText: 'GPIO' }).first().click()
  await p.waitForTimeout(2200)
  const gpioW = await p.$$eval('.plg-cards > .plg-card', (els) => els.map((e) => Math.round(e.getBoundingClientRect().width)))
  h.check('GPIO 表单并排', gpioW.length >= 3 && gpioW[1] < 700 && gpioW[2] < 700, gpioW)
  await h.shot(p, 'grid-gpio')

  // 安全与账号：kv 与表格混排不产生半行空洞
  await open('sysop-sec', 2500)
  await h.shot(p, 'grid-sec')

  // 存储：挂载点表整行 + 目录树整行
  await open('sysinfo-storage', 2500)
  await h.shot(p, 'grid-storage')

  // 进程快照：汇总 kv 整行 + 进程表整行 + 详情表单整行
  await open('sysinfo-proc', 3000)
  const procW = await p.$$eval('.plg-cards > .plg-card', (els) => els.map((e) => Math.round(e.getBoundingClientRect().width)))
  // 负载 kv 与进程表整行，信号/详情两张单字段表单并排
  h.check('进程页表格整行、表单并排', procW.length >= 2 && procW[0] > 700 && procW[1] > 700 &&
    procW.slice(2).every((w) => w < 700), procW)
  await h.shot(p, 'grid-proc')

  // 手机宽度：单列、表格可横向滚动
  await p.setViewportSize({ width: 390, height: 844 })
  await open('sysop-dev', 2500)
  const mcols = await p.$$eval('.plg-cards > .plg-card', (els) => els.map((e) => Math.round(e.getBoundingClientRect().width)))
  h.check('手机单列', mcols.every((w) => w < 380), mcols)
  // 手机上分组收进 meta 行的下拉：胶囊平铺在 390px 下要占 2 行，把首屏挤掉一半
  h.check('手机端分组改成下拉', (await p.locator('.plg-cats').count()) === 0 &&
    (await p.locator('.plg-group-sel').count()) === 1, '')
  const cardTop = await p.locator('.plg-cards > .plg-card').first()
    .evaluate((e) => Math.round(e.getBoundingClientRect().top))
  // 预算 350：设备头（含活跃时间）+ 插件切换 + meta 行，超过就是导航又长胖了
  h.check('首屏不被导航占满（首个卡片在 350px 内）', cardTop > 0 && cardTop <= 350, cardTop)
  await p.locator('.plg-group-sel').click()
  await p.locator('.el-select-dropdown__item:visible', { hasText: 'GPIO' }).first().click()
  await p.waitForTimeout(1000)
  const active = (await p.locator('.plg-cards .plg-card-t').allInnerTexts()).map((x) => x.trim())
  h.check('下拉切换分组', active.some((x) => x.includes('GPIO')), active)
  const scrollable = await p.$$eval('.plg-table-wrap', (els) => els.some((e) => e.scrollWidth > e.clientWidth))
  h.check('窄屏表格可横向滚动', scrollable, '')
  // 可滚动时必须给出提示，否则表格右边缘看起来像被裁断
  h.check('窄屏可滚动表格有滑动提示', (await p.locator('.plg-swipe').count()) >= 1, '')

  // 网络连接的端口列要落在可视区：弹性列在手机上会把整列推出屏幕
  await open('sysinfo-net', 2600)
  const conn = p.locator('.plg-card').filter({ has: p.locator('.el-segmented') }).first()
  const cardBox = await conn.boundingBox()
  const portTh = await conn.locator('.plg-table th', { hasText: '端口' }).first().boundingBox()
  h.check('手机端端口列在可视区', portTh && cardBox && portTh.x < cardBox.x + cardBox.width - 6,
    { portX: portTh && Math.round(portTh.x), cardRight: cardBox && Math.round(cardBox.x + cardBox.width) })
  await h.shot(p, 'grid-mobile-net')
  await h.shot(p, 'grid-mobile')

  // 服务表：手机上操作收进一个下拉（5 个文字按钮会占 200px，把数据列挤出去）
  await open('sysop-svc', 2600)
  const svcCard = p.locator('.plg-card').filter({ has: p.locator('.plg-facet') }).first()
  await svcCard.locator('.plg-table tbody tr').first().waitFor({ timeout: 30000 }).catch(() => {})
  const rowBtns = (await svcCard.locator('.plg-table tbody tr').first().locator('button').allInnerTexts())
    .map((x) => x.trim())
  h.check('手机端服务操作是一个下拉', rowBtns.length === 1 && rowBtns[0].includes('操作'), rowBtns)
  // 三列（服务/状态/操作）合计约 322px，不该再出现横向滚动
  const svcWrap = await svcCard.locator('.plg-table-wrap').evaluate((e) => ({ sw: e.scrollWidth, cw: e.clientWidth }))
  h.check('手机端服务表不需要横向滚动', svcWrap.sw <= svcWrap.cw + 2, svcWrap)
  await h.shot(p, 'grid-mobile-svc')
  await svcCard.locator('.plg-table tbody tr').first().locator('button').first().click()
  await p.waitForSelector('.el-dropdown-menu:visible', { timeout: 5000 })
  const acts = (await p.locator('.el-dropdown-menu:visible').innerText()).replace(/\s+/g, ' ')
  h.check('服务下拉里是启停动作', /启动|停止|重启/.test(acts), acts)
  await p.keyboard.press('Escape')

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})().catch((e) => { console.error('THROW', e); process.exit(1) })

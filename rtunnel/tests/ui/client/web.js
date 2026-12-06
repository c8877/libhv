// client 本地控制台：令牌门槛、设置页、relay 设备列表、设备详情与端口映射。
//
// run-ui.sh 会起一个独立的 rtunnel-client（--web，不预置地址）、两台 agent，
// 并给测试接入账号绑定一个只含 uitest/uitest2 的权限组：
//   C     client 控制台地址
//   CTOK  接入令牌（rtk-）
//   RP    relay 隧道端口
//   FPORT 一个空闲的本地监听端口（端口映射用）
//   DEV   第一台设备 devid（uitest）
const { C, CTOK, RP, FPORT, DEV, check, launch, openPage, shot, finish } = require('../lib/harness')

;(async () => {
  check('已注入 client 地址与令牌', !!C && !!CTOK && !!RP,
    { C, RP, tok: CTOK ? CTOK.slice(0, 8) + '…' : '' })
  if (!C || !CTOK || !RP) return finish()

  const browser = await launch()
  const { page, errs } = await openPage(browser)

  // ---- 令牌门槛 ------------------------------------------------------------
  await page.goto(C + '/')
  await page.waitForSelector('#tokeninput', { timeout: 15000 })
  check('未带令牌先要求输入', await page.locator('#tokeninput').isVisible())

  await page.fill('#tokeninput', 'bad-token')
  await page.click('button:has-text("保存")')
  await page.waitForSelector('.el-message', { timeout: 5000 })
  check('错误令牌被拒绝', (await page.locator('.el-message').innerText()).includes('访问令牌无效'),
    await page.locator('.el-message').innerText())
  check('错误令牌不放行页面', await page.locator('#tokeninput').isVisible())

  await page.fill('#tokeninput', 'uitok')
  await page.click('button:has-text("保存")')
  await page.waitForSelector('.side-menu', { timeout: 10000 })
  await page.waitForTimeout(600)

  // ---- 布局与设置页 --------------------------------------------------------
  check('侧边导航有五项', (await page.locator('.side-menu .el-menu-item').count()) === 5,
    await page.locator('.side-menu .el-menu-item').allInnerTexts())
  check('默认进入设备页', (await page.locator('.page-title').innerText()).includes('设备'),
    await page.locator('.page-title').innerText())

  await page.locator('.side-menu .el-menu-item', { hasText: '设置' }).click()
  await page.waitForSelector('#conn-server', { timeout: 10000 })
  await page.waitForTimeout(400)

  check('设置页用 Element 组件', (await page.locator('.el-descriptions').count()) >= 1)
  check('默认隧道端口 18443', (await page.inputValue('#conn-port')) === '18443',
    await page.inputValue('#conn-port'))
  check('默认不预填 127.0.0.1', (await page.inputValue('#conn-server')) === '',
    await page.inputValue('#conn-server'))
  check('未配置时状态明确', (await page.locator('#ov-state').innerText()).includes('未配置令牌'),
    await page.locator('#ov-state').innerText())

  const hint = await page.locator('.panel', { hasText: '连接与鉴权' }).innerText()
  check('提示同时写明 18443 与 9443 的区别', hint.includes('18443') && hint.includes('9443'), hint)

  // 状态每 2s 轮询一次；光标离开后也不能把刚输入的内容冲掉
  await page.fill('#conn-server', '192.168.1.133')
  await page.click('#conn-port')
  await page.waitForTimeout(2600)
  check('轮询不覆盖已输入的 relay 地址',
    (await page.inputValue('#conn-server')) === '192.168.1.133', await page.inputValue('#conn-server'))
  await page.fill('#conn-server', '')

  await page.locator('.panel', { hasText: 'SOCKS5' }).locator('.el-switch').click()
  await page.waitForTimeout(2600)
  check('轮询不覆盖 SOCKS5 开关', await page.locator('#socks-enabled').isChecked())
  await page.locator('.panel', { hasText: 'SOCKS5' }).locator('.el-switch').click()

  // 只填令牌、不填地址：表单校验必须拦住，而不是悄悄连本机
  await page.fill('#conn-token', CTOK)
  await page.click('button:has-text("保存并重连")')
  await page.waitForSelector('.el-form-item__error', { timeout: 5000 })
  check('空地址被拒绝', (await page.locator('.el-form-item__error').first().innerText()).includes('请填写 relay 地址'),
    await page.locator('.el-form-item__error').first().innerText())

  await page.fill('#conn-server', '127.0.0.1')
  await page.fill('#conn-port', RP)
  await page.click('button:has-text("保存并重连")')

  let online = false
  for (let i = 0; i < 30; i++) {
    await page.waitForTimeout(500)
    if ((await page.locator('#state').innerText()).includes('已连接')) { online = true; break }
  }
  check('从页面连上 relay', online, await page.locator('#state').innerText())
  check('显示令牌所属账号', (await page.locator('#ov-user').innerText()) === 'uiclient',
    await page.locator('#ov-user').innerText())
  check('地址列表是 host:port', (await page.locator('#ov-endpoints').innerText()).trim() === '127.0.0.1:' + RP,
    await page.locator('#ov-endpoints').innerText())
  await shot(page, 'client-settings')

  // ---- 设备列表：来自 relay，按权限组过滤 --------------------------------
  await page.locator('.side-menu .el-menu-item', { hasText: '设备' }).click()
  await page.waitForSelector('.dev-table', { timeout: 10000 })

  let rows = 0
  for (let i = 0; i < 40; i++) {
    rows = await page.locator('.dev-table .el-table__row').count()
    if (rows >= 2) break
    await page.waitForTimeout(500)
  }
  check('设备列表拿到 relay 的两台设备', rows === 2, rows)
  await page.waitForTimeout(600)
  await shot(page, 'client-devices')
  const listText = await page.locator('.dev-table').innerText()
  check('设备列表包含 uitest', listText.includes(DEV), listText.slice(0, 300))
  check('设备列表包含 uitest2', listText.includes('uitest2'), listText.slice(0, 300))
  check('设备列表显示能力标签', listText.includes('端口') || listText.includes('串口'), listText.slice(0, 300))

  // 搜索过滤：输入 uitest2 后只剩一行
  await page.locator('.dev-search input').fill('uitest2')
  await page.waitForTimeout(300)
  check('搜索过滤按设备 ID 生效', (await page.locator('.dev-table .el-table__row').count()) === 1,
    await page.locator('.dev-table .el-table__row').count())
  await page.locator('.dev-search input').fill('')
  await page.waitForTimeout(300)

  // 只显示在线
  await page.locator('.el-segmented__item', { hasText: '在线' }).click()
  await page.waitForTimeout(300)
  check('在线过滤保留两台', (await page.locator('.dev-table .el-table__row').count()) === 2)
  await page.locator('.el-segmented__item', { hasText: '全部' }).click()

  // ---- 设备详情 ------------------------------------------------------------
  await page.locator('.dev-table .el-table__row', { hasText: DEV }).first().click()
  await page.waitForSelector('.devid-lg', { timeout: 10000 })
  await page.waitForTimeout(1200)
  check('进入设备详情', (await page.locator('.devid-lg').innerText()) === DEV,
    await page.locator('.devid-lg').innerText())
  check('详情显示在线', (await page.locator('#dev-online').innerText()).includes('在线'),
    await page.locator('#dev-online').innerText())

  const devText = await page.locator('.app-main').innerText()
  check('详情展示 agent 端口能力', devText.includes('22'), devText.slice(0, 400))
  check('详情展示 agent 串口能力', devText.includes('/dev/ttyS0'), devText.slice(0, 600))
  check('详情展示权限来源', devText.includes('接入权限端口') || devText.includes('权限不限'),
    devText.slice(0, 800))
  await shot(page, 'client-device')

  // ---- 端口映射：从设备页直接给这台设备加 --------------------------------
  if (FPORT) {
    const pane = page.locator('.el-tab-pane').filter({ hasText: '本机映射到设备端口' })
    await page.waitForTimeout(300)
    const localPort = pane.locator('.el-form-item').filter({ hasText: '本机端口' }).locator('input')
    await localPort.fill(FPORT)
    await pane.locator('button:has-text("添加映射")').click()
    await page.waitForTimeout(1200)
    const tableText = await pane.locator('.el-table').innerText()
    check('设备页映射出现在表格里', tableText.includes(String(FPORT)), tableText)
    check('映射记录带设备 ID', (await page.locator('.app-main').innerText()).includes(DEV))

    // 侧栏端口映射页也能看到同一行
    await page.locator('.side-menu .el-menu-item', { hasText: '端口映射' }).click()
    await page.waitForTimeout(800)
    check('端口映射页共享同一份数据',
      (await page.locator('.app-main .el-table').innerText()).includes(String(FPORT)),
      await page.locator('.app-main .el-table').innerText())
  }

  // ---- 收藏设备：写入 client.db，可按名称搜索 ----------------------------
  await page.locator('.side-menu .el-menu-item', { hasText: '设备' }).click()
  await page.waitForTimeout(500)
  await page.locator('.dev-table .el-table__row', { hasText: DEV }).first().click()
  await page.waitForSelector('.devid-lg', { timeout: 10000 })
  await page.waitForTimeout(800)
  await page.locator('.hero-acts button', { hasText: '收藏' }).click()
  await page.waitForSelector('.el-dialog', { timeout: 5000 })
  await page.locator('.el-dialog .el-form-item').filter({ hasText: '名称' }).locator('input').fill('UI 测试设备')
  await page.locator('.el-dialog button:has-text("保存到 client.db")').click()
  await page.waitForTimeout(1000)
  check('收藏后按钮变为编辑', (await page.locator('.app-main').innerText()).includes('编辑收藏'),
    (await page.locator('.app-main').innerText()).slice(0, 300))
  check('详情标记已收藏', (await page.locator('.dev-hero').innerText()).includes('已收藏'),
    await page.locator('.dev-hero').innerText())

  await page.locator('.side-menu .el-menu-item', { hasText: '设备' }).click()
  await page.waitForTimeout(500)
  await page.locator('.dev-search input').fill('UI 测试设备')
  await page.waitForTimeout(400)
  check('按收藏名称也能搜到设备',
    (await page.locator('.dev-table .el-table__row').count()) === 1,
    await page.locator('.dev-table .el-table__row').count())
  await page.locator('.dev-search input').fill('')

  // ---- 会话页保留 ----------------------------------------------------------
  await page.locator('.side-menu .el-menu-item', { hasText: '会话' }).click()
  await page.waitForTimeout(300)
  check('会话页两张表都在', (await page.locator('.el-table').count()) === 2,
    await page.locator('.el-table').count())

  // 手机宽度：侧栏折成顶部横向菜单，不能出现横向滚动
  await page.locator('.side-menu .el-menu-item', { hasText: '设备' }).click()
  await page.setViewportSize({ width: 390, height: 844 })
  await page.waitForTimeout(700)
  const noOverflow = await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth + 1)
  check('手机宽度无横向溢出', noOverflow,
    await page.evaluate(() => [document.documentElement.scrollWidth, window.innerWidth]))
  await shot(page, 'client-mobile')

  // 手机上的设备详情：信息卡改成单列，hero 不能被 flex-basis 撑出大片空白
  const row = page.locator('.dev-table .el-table__row').first()
  if (await row.count()) {
    await row.locator('button', { hasText: '进入' }).first().click()
    await page.waitForSelector('.devid-lg', { timeout: 10000 })
    await page.waitForTimeout(1200)
    const heroH = await page.locator('.dev-hero').evaluate((el) => el.getBoundingClientRect().height)
    check('手机：设备 hero 没有被撑高', heroH < 260, heroH)
    const descCols = await page.locator('.el-descriptions__table').first().evaluate((el) => {
      const firstRow = el.querySelector('tr')
      return firstRow ? firstRow.children.length : 0
    })
    check('手机：设备信息是单列', descCols === 2, descCols)
    const detailOverflow = await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth + 1)
    check('手机：设备详情无横向溢出', detailOverflow,
      await page.evaluate(() => [document.documentElement.scrollWidth, window.innerWidth]))
    check('手机：设备详情渲染出信息', (await page.locator('.devid-lg').innerText()).length > 0)
    await shot(page, 'client-mobile-device')
  }

  check('无脚本错误', errs.length === 0, errs)

  await shot(page, 'client-web')
  await browser.close()
  finish()
})()

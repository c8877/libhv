// client 本地控制台：令牌门槛、设置页、relay 设备列表、设备详情与端口映射。
//
// run-ui.sh 会起一个独立的 rtunnel-client（--web，不预置地址）、两台 agent，
// 并给测试接入账号绑定一个只含 uitest/uitest2 的权限组：
//   C     client 控制台地址
//   CTOK  接入令牌（rtk-）
//   RP    relay 隧道端口
//   FPORT 一个空闲的本地监听端口（端口映射用）
//   DEV   第一台设备 devid（uitest）
//   TTY1 / TTY2  两台 agent 上真实可打开的串口路径（run-ui.sh 现开 PTY）
const { C, C2, CTOK, C2TOK, RP, FPORT, TTY1, TTY2, DEV, check, launch, openPage, shot, finish } = require('../lib/harness')
const PLUGIN_PKG = process.env.UI_CLIENT_PLUGIN_PKG || ''
const PLUGIN_DIR = process.env.UI_CLIENT_PLUGIN_DIR || ''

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
  // 通道是主入口：设备 / 通道 / 设置，不再按端口、串口、会话分三页
  check('侧边导航是设备/通道/插件/设置', (await page.locator('.side-menu .el-menu-item').count()) === 4,
    await page.locator('.side-menu .el-menu-item').allInnerTexts())
  const menuTexts = await page.locator('.side-menu .el-menu-item').allInnerTexts()
  check('导航包含插件入口', menuTexts.some((t) => t.includes('插件')), menuTexts)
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
  check('详情展示 agent 串口能力', devText.includes(TTY1), devText.slice(0, 600))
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

    // 侧栏通道页也能看到同一行：通道是「本机端点 ↔ 设备资源」的统一视图
    await page.locator('.side-menu .el-menu-item', { hasText: '通道' }).click()
    await page.waitForSelector('.chan-table', { timeout: 8000 })
    await page.waitForTimeout(500)
    check('通道页共享同一份数据',
      (await page.locator('.chan-table').innerText()).includes(String(FPORT)),
      await page.locator('.chan-table').innerText())

    // 从通道页建立一条新通道，再关掉
    const rowsBefore = await page.locator('.chan-table .el-table__row').count()
    await page.locator('.panel-head button', { hasText: '建立通道' }).click()
    await page.waitForSelector('.el-dialog', { timeout: 5000 })
    await shot(page, 'client-channel-create')
    const devItem = page.locator('.el-dialog .el-form-item').filter({
      has: page.locator('.el-form-item__label', { hasText: /^设备$/ }),
    })
    const pickedDev = await devItem.locator('.el-select').innerText()
    check('建立通道默认选中在线设备', pickedDev.trim().length > 0, pickedDev)
    // 资源来自 relay 回的 caps，等它落到下拉里再提交
    await page.waitForFunction(() => {
      const el = document.querySelector('.el-dialog .el-form-item:nth-of-type(2) input')
      return el && String(el.value || '').length > 0
    }, { timeout: 5000 }).catch(() => {})
    await page.locator('.el-dialog button:has-text("建立")').click()
    await page.waitForTimeout(1500)
    const rowsAfter = await page.locator('.chan-table .el-table__row').count()
    check('通道页新建立一条通道', rowsAfter === rowsBefore + 1, rowsBefore + '->' + rowsAfter)
    const lastText = await page.locator('.last-created').innerText().catch(() => '')
    check('建立后给出本机端点', lastText.includes('127.0.0.1:'), lastText)
    await page.locator('.chan-table .el-table__row').last().locator('button', { hasText: '关闭' }).click()
    await page.waitForSelector('.el-message-box', { timeout: 5000 })
    await page.locator('.el-message-box button', { hasText: '关闭' }).click()
    await page.waitForTimeout(900)
    check('关闭后通道从列表消失',
      (await page.locator('.chan-table .el-table__row').count()) === rowsBefore,
      await page.locator('.chan-table .el-table__row').count())
  }

  // ---- 串口：同设备多路、独占、只读监听、强制接管 ------------------------
  if (TTY1 && TTY2) {
    await page.locator('.side-menu .el-menu-item', { hasText: '设备' }).click()
    await page.waitForTimeout(500)
    await page.locator('.dev-table .el-table__row', { hasText: DEV }).first().click()
    await page.waitForSelector('.devid-lg', { timeout: 10000 })
    await page.waitForTimeout(800)
    await page.locator('.el-tabs__item', { hasText: '串口' }).click()
    await page.waitForTimeout(400)

    const pane = page.locator('.panel', { hasText: '打开串口' })
    const pathBox = pane.locator('.el-form-item').filter({ hasText: '设备串口' }).locator('input')
    const linkBox = pane.locator('.el-form-item').filter({ hasText: '本地链接' }).locator('input')
    const ttyRows = () => page.locator('.tty-table .el-table__row').count()

    async function openTty(path, link, mode) {
      await pathBox.fill(path)
      await pathBox.press('Enter')
      await linkBox.fill(link)
      if (mode) await pane.locator('.el-radio-button', { hasText: mode }).click()
      await pane.locator('button:has-text("打开")').click()
      await page.waitForTimeout(1300)
    }

    await openTty(TTY1, '/tmp/ui-tty1')
    await openTty(TTY2, '/tmp/ui-tty2')
    let ttyText = await page.locator('.tty-table').innerText()
    check('同一设备可同时打开两个串口', (await ttyRows()) === 2, ttyText.slice(0, 300))
    check('串口会话带本地链接', ttyText.includes('/tmp/ui-tty1') && ttyText.includes('/tmp/ui-tty2'),
      ttyText.slice(0, 300))

    // 同一路径普通打开第二次：本地直接拒绝，不再多开一个抢字节的 fd
    await openTty(TTY1, '/tmp/ui-tty1-dup')
    check('同一串口普通打开第二次被拒',
      (await page.locator('.el-message').last().innerText()).includes('已经打开'),
      await page.locator('.el-message').last().innerText())
    check('重复打开没有新增会话', (await ttyRows()) === 2, await ttyRows())

    // 另一个 client 抢同一串口：agent 必须拒绝（本地预检查管不到对端）
    if (C2 && C2TOK) {
      async function c2(path, opt = {}) {
        const r = await fetch(C2 + '/api/v1/' + path, {
          method: opt.method || 'GET',
          headers: { 'Content-Type': 'application/json', 'X-Rtunnel-Token': C2TOK },
          body: opt.body === undefined ? undefined : JSON.stringify(opt.body),
        })
        return await r.json()
      }
      await c2('connection', { method: 'POST', body: { server: '127.0.0.1:' + RP, token: CTOK } })
      let c2online = false
      for (let i = 0; i < 30; i++) {
        await new Promise((r) => setTimeout(r, 300))
        if ((await c2('status')).state === 'ready') { c2online = true; break }
      }
      check('第二个 client 也连上 relay', c2online)
      await c2('tty', { method: 'POST', body: { devid: DEV, path: TTY1, link: '/tmp/ui-tty1-c2' } })
      let busy = ''
      for (let i = 0; i < 12; i++) {
        await new Promise((r) => setTimeout(r, 200))
        const st = await c2('status')
        if (st.tty_error && st.tty_error_ms) { busy = st.tty_error; break }
      }
      check('agent 拒绝第二个 owner 并说明原因', busy.includes('tty busy'), busy)
      check('第二个 client 没有多出会话', ((await c2('status')).ttys || []).length === 0,
        (await c2('status')).ttys)
    }

    // 只读监听：与读写会话并存
    await page.locator('.tty-table .el-table__row', { hasText: TTY1 }).locator('button', { hasText: '只读监听' }).click()
    await page.waitForTimeout(1500)
    ttyText = await page.locator('.tty-table').innerText()
    check('只读监听与读写会话并存', (await ttyRows()) === 3 && ttyText.includes('只读监听'),
      ttyText.slice(0, 300))

    // 强制接管：旧读写会话和它的监听一起结束
    await openTty(TTY1, '/tmp/ui-tty1b', '强制接管')
    ttyText = await page.locator('.tty-table').innerText()
    check('强制接管替换旧会话', (await ttyRows()) === 2 && ttyText.includes('/tmp/ui-tty1b'),
      ttyText.slice(0, 300))
    check('接管后旧链接与监听都不在',
      !/\/tmp\/ui-tty1(?!b)/.test(ttyText) &&
        (await page.locator('.tty-table .el-tag', { hasText: '只读监听' }).count()) === 0,
      ttyText.slice(0, 300))
    await shot(page, 'client-tty')

    // 通道页：跨设备同一路径互不影响（串口表与端口通道在同一页）
    await page.locator('.side-menu .el-menu-item', { hasText: '通道' }).click()
    await page.waitForTimeout(800)
    check('串口页汇总所有设备会话', (await ttyRows()) === 2, await ttyRows())

    const ttyPane = page.locator('.panel', { hasText: '打开串口' })
    const pickDev = ttyPane.locator('.el-form-item').filter({ hasText: '设备' }).first().locator('input')
    const pickPath = ttyPane.locator('.el-form-item').filter({ hasText: '设备串口' }).locator('input')
    const pickLink = ttyPane.locator('.el-form-item').filter({ hasText: '本地链接' }).locator('input')
    await pickDev.fill('uitest2')
    await pickDev.press('Enter')
    await page.waitForTimeout(400)
    await pickPath.fill(TTY1)
    await pickPath.press('Enter')
    await pickLink.fill('/tmp/ui-tty1-d2')
    await ttyPane.locator('button:has-text("打开")').click()
    await page.waitForTimeout(1500)
    ttyText = await page.locator('.tty-table').innerText()
    check('另一台设备可用同一路径再开一条', (await ttyRows()) === 3 && ttyText.includes('uitest2'),
      ttyText.slice(0, 400))
    await shot(page, 'client-tty-all')

    // 关掉 TTY2 那条
    await page.locator('.tty-table .el-table__row', { hasText: '/tmp/ui-tty2' })
      .locator('button', { hasText: '关闭' }).click()
    await page.waitForSelector('.el-message-box', { timeout: 5000 })
    await page.locator('.el-message-box button', { hasText: '关闭' }).click()
    await page.waitForTimeout(1000)
    check('关闭一条串口会话', (await ttyRows()) === 2 &&
      !(await page.locator('.tty-table').innerText()).includes('/tmp/ui-tty2'), await ttyRows())

    // 会话表键盘：聚焦后 ↑↓ 选行、Enter 复制本地链接（行内按钮不抢）
    const ttyWrap = page.locator('.table-wrap').filter({ has: page.locator('.tty-table') }).first()
    await ttyWrap.focus()
    await page.keyboard.press('ArrowDown')
    await page.waitForTimeout(200)
    check('串口表方向键选中一行', (await page.locator('.tty-table tr.current-row').count()) === 1)
    await page.keyboard.press('Enter')
    await page.waitForTimeout(700)
    // 上一步「已关闭」的提示可能还在，取所有提示里是否出现复制结果
    const msgs = await page.locator('.el-message').allInnerTexts()
    check('串口表 Enter 复制本地链接', msgs.some((m) => m.includes('复制')), msgs)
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

  // ---- 通道页：端口 / 串口 / 整机网络三类资源在同一页 -------------------
  await page.locator('.side-menu .el-menu-item', { hasText: '通道' }).click()
  await page.waitForSelector('.chan-table', { timeout: 8000 })
  await page.waitForTimeout(500)
  const chanMain = await page.locator('.app-main').innerText()
  check('通道页同时给出端口、串口与整机网络', chanMain.includes('端口') && chanMain.includes('串口') &&
    chanMain.includes('整机网络'), chanMain.slice(0, 400))
  check('通道页说明 SOCKS5 用法', chanMain.includes('socks5-hostname') || chanMain.includes('SOCKS5'),
    chanMain.slice(0, 400))
  await shot(page, 'client-channels')

  // ---- 插件页：状态、schema 卡片、调用 op、上传本地包安装 ------------------
  await page.locator('.side-menu .el-menu-item', { hasText: '插件' }).click()
  await page.waitForTimeout(900)
  check('插件页标题为插件', (await page.locator('.page-title').innerText()).includes('插件'),
    await page.locator('.page-title').innerText())
  check('插件目录初始为空', (await page.locator('.app-main').innerText()).includes('本机还没有安装插件'),
    (await page.locator('.app-main').innerText()).slice(0, 200))
  if (PLUGIN_PKG) {
    await page.locator('.panel-head button', { hasText: '安装插件' }).click()
    await page.waitForSelector('.el-dialog', { timeout: 5000 })
    await page.locator('.el-dialog input[type=file]').setInputFiles(PLUGIN_PKG)
    await page.waitForTimeout(400)
    await page.locator('.el-dialog button', { hasText: '安装' }).last().click()
    let installed = false
    for (let i = 0; i < 30; i++) {
      await page.waitForTimeout(300)
      if ((await page.locator('.el-table .el-table__row', { hasText: 'client-netprobe' }).count()) > 0) {
        installed = true
        break
      }
    }
    check('上传本地插件包安装成功', installed, (await page.locator('.app-main').innerText()).slice(0, 300))
    const row = page.locator('.el-table .el-table__row', { hasText: 'client-netprobe' }).first()
    check('插件列表展示状态与版本', installed &&
      (await row.innerText()).includes('1.0.0') && (await row.innerText()).includes('已加载'),
      installed ? await row.innerText() : '')
    await row.locator('button', { hasText: '界面' }).click()
    const dw = page.locator('.el-drawer', { has: page.locator('.plug-detail-head') })
    await dw.waitFor({ state: 'visible', timeout: 5000 })
    await page.waitForTimeout(1500)
    const dwText = await dw.innerText()
    check('插件详情展示信息描述', dwText.includes('client-netprobe') && dwText.includes('1.0.0') &&
      dwText.includes('启用'), dwText.slice(0, 400))
    check('插件 schema 渲染出卡片', (await dw.locator('.plg-card').count()) >= 2,
      await dw.locator('.plg-card').count())
    await page.waitForTimeout(1000)
    const cardsText = await dw.innerText()
    check('about 卡片显示宿主类型 client', cardsText.includes('client'), cardsText.slice(0, 500))
    const tcpCard = dw.locator('.plg-card', { hasText: 'TCP 连通性' }).first()
    await tcpCard.locator('input').first().fill('127.0.0.1')
    const portItem = tcpCard.locator('.el-form-item').filter({ hasText: '端口' }).first()
    await portItem.locator('input').fill(String(RP))
    await portItem.locator('input').press('Enter')
    await page.waitForTimeout(300)
    await tcpCard.locator('button', { hasText: '探测' }).click()
    let ok = false
    for (let i = 0; i < 30; i++) {
      await page.waitForTimeout(300)
      const t = await tcpCard.innerText()
      if (t.includes('可达true') || t.includes('可达 true')) { ok = true; break }
    }
    check('卡片表单调用 tcp_connect 显示结果', ok, (await tcpCard.innerText()).slice(0, 300))
    await shot(page, 'client-plugin-drawer')
    await dw.locator('.el-drawer__close-btn').click()
    await page.waitForTimeout(800)
    // 停用/启用切换
    await page.locator('.el-table .el-table__row', { hasText: 'client-netprobe' }).locator('button', { hasText: '停用' }).click()
    await page.waitForTimeout(900)
    check('列表支持停用插件',
      (await page.locator('.el-table .el-table__row', { hasText: 'client-netprobe' }).innerText()).includes('已停用'),
      await page.locator('.el-table .el-table__row', { hasText: 'client-netprobe' }).innerText())
    await page.locator('.el-table .el-table__row', { hasText: 'client-netprobe' }).locator('button', { hasText: '启用' }).click()
    await page.waitForTimeout(900)
    await shot(page, 'client-plugins')
  } else {
    check('已准备 client 插件安装包', false, '缺少 UI_CLIENT_PLUGIN_PKG')
  }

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

  // 手机上的通道页（含串口表）：列多了表格自己横向滚动，页面本身不能溢出
  await page.locator('.side-menu .el-menu-item', { hasText: '通道' }).click()
  await page.waitForSelector('.tty-table', { timeout: 8000 })
  await page.waitForTimeout(700)
  check('手机：通道页无横向溢出',
    await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth + 1),
    await page.evaluate(() => [document.documentElement.scrollWidth, window.innerWidth]))
  await shot(page, 'client-mobile-tty')

  check('无脚本错误', errs.length === 0, errs)

  await shot(page, 'client-web')
  await browser.close()
  finish()
})()

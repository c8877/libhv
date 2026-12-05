// client 本地控制台：令牌门槛、默认值、表单校验、轮询不覆盖，以及从页面里连接 relay。
//
// run-ui.sh 会起一个独立的 rtunnel-client（--web，不预置地址）并签发一个 rtk- 令牌：
//   C     client 控制台地址
//   CTOK  令牌明文
//   RP    relay 隧道端口
//   FPORT 一个空闲的本地监听端口（端口映射用）
const { C, CTOK, RP, FPORT, check, launch, openPage, shot, finish } = require('../lib/harness')

;(async () => {
  check('已注入 client 地址与令牌', !!C && !!CTOK && !!RP,
    { C, RP, tok: CTOK ? CTOK.slice(0, 8) + '…' : '' })
  if (!C || !CTOK || !RP) return finish()

  const browser = await launch()
  const { page, errs } = await openPage(browser)

  // 首次打开没有 token：先要令牌；错误令牌不能放行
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
  await page.waitForSelector('#conn-server', { timeout: 10000 })
  await page.waitForTimeout(600)

  check('页面用 Element 组件', (await page.locator('.el-tabs').count()) === 1 &&
    (await page.locator('.el-table').count()) >= 2)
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
  await page.fill('#conn-port', '18443')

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
  check('空地址不产生连接', (await page.locator('#ov-state').innerText()).includes('未配置'),
    await page.locator('#ov-state').innerText())

  // 地址 + 端口分开填：地址留主机，端口填 relay 隧道端口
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
  check('连接成功后不显示错误', (await page.locator('.panel', { hasText: '连接状态' }).locator('.el-alert').count()) === 0,
    await page.locator('.panel', { hasText: '连接状态' }).innerText())

  // 端口映射：Element 表格 + 表单，真正走一遍添加和删除
  if (FPORT) {
    await page.locator('.el-tabs__item', { hasText: '端口映射' }).click()
    const pane = page.locator('.el-tab-pane', { hasText: '端口映射' })
    await pane.locator('input[placeholder="板子 devid"]').fill('uitest')
    await pane.locator('input[role="spinbutton"]').first().fill(FPORT)
    await page.click('button:has-text("添加")')
    await page.waitForTimeout(800)
    check('映射出现在表格里', (await pane.locator('.el-table__row').innerText()).includes('uitest'),
      await pane.locator('.el-table__row').innerText())

    await pane.locator('button:has-text("删除")').first().click()
    await page.waitForSelector('.el-message-box', { timeout: 5000 })
    await page.locator('.el-message-box button:has-text("删除")').click()
    await page.waitForTimeout(800)
    check('删除后表格为空', (await pane.locator('.el-table__row').count()) === 0,
      await pane.locator('.el-table__body').innerText())
  }

  // 串口页：参数控件有值；缺设备 ID 时表单校验拦住
  await page.locator('.el-tabs__item', { hasText: '串口' }).click()
  const ttyPane = page.locator('.el-tab-pane', { hasText: '串口转发' })
  const ttyText = await ttyPane.innerText()
  check('串口参数有默认值',
    (await ttyPane.locator('input[role="spinbutton"]').first().inputValue()) === '115200' &&
    ttyText.includes('未打开'), ttyText)
  await page.click('button:has-text("打开")')
  await page.waitForTimeout(400)
  check('串口缺设备 ID 被拦住', (await ttyPane.locator('.el-form-item__error').first().innerText()).includes('请填写设备 ID'),
    await ttyPane.locator('.el-form-item__error').first().innerText())

  await page.locator('.el-tabs__item', { hasText: '会话' }).click()
  check('会话页两张表都在', (await page.locator('.el-tab-pane', { hasText: '活动会话' }).locator('.el-table').count()) === 2)

  check('无脚本错误', errs.length === 0, errs)

  await shot(page, 'client-web')
  await browser.close()
  finish()
})()

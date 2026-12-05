// client 本地控制台：默认值、空地址校验，以及从页面里连接 relay。
//
// run-ui.sh 会起一个独立的 rtunnel-client（--web，不预置地址）并签发一个 rtk- 令牌：
//   C    client 控制台地址
//   CTOK 令牌明文
//   RP   relay 隧道端口
const { C, CTOK, RP, check, launch, openPage, shot, finish } = require('../lib/harness')

;(async () => {
  check('已注入 client 地址与令牌', !!C && !!CTOK && !!RP, { C, RP, tok: CTOK ? CTOK.slice(0, 8) + '…' : '' })
  if (!C || !CTOK || !RP) return finish()

  const browser = await launch()
  const { page, errs } = await openPage(browser)

  await page.goto(C + '/?token=uitok')
  await page.waitForSelector('#connform', { timeout: 15000 })
  await page.waitForTimeout(1000)

  check('默认隧道端口 18443', (await page.inputValue('#conn-port')) === '18443',
    await page.inputValue('#conn-port'))
  check('默认不预填 127.0.0.1', (await page.inputValue('#conn-server')) === '',
    await page.inputValue('#conn-server'))
  check('未配置时状态明确', (await page.locator('#ov-state').innerText()).includes('未配置令牌'),
    await page.locator('#ov-state').innerText())

  const hint = await page.locator('.card', { hasText: '连接与鉴权' }).innerText()
  check('提示同时写明 18443 与 9443 的区别', hint.includes('18443') && hint.includes('9443'), hint)

  // 状态每 2s 轮询一次；光标离开后也不能把刚输入的内容冲掉
  await page.fill('#conn-server', '192.168.1.133')
  await page.click('#conn-port')
  await page.waitForTimeout(2600)
  check('轮询不覆盖已输入的 relay 地址',
    (await page.inputValue('#conn-server')) === '192.168.1.133', await page.inputValue('#conn-server'))
  await page.fill('#conn-server', '')
  await page.fill('#conn-port', '18443')

  await page.locator('#socks-enabled').check()
  await page.waitForTimeout(2600)
  check('轮询不覆盖 SOCKS5 开关', await page.locator('#socks-enabled').isChecked())
  await page.locator('#socks-enabled').uncheck()

  // 只填令牌、不填地址：不能悄悄连本机
  await page.fill('#conn-token', CTOK)
  await page.click('#connform button[type=submit]')
  await page.waitForTimeout(500)
  check('空地址被拒绝', (await page.locator('#toast').innerText()).includes('请填写 relay 地址'),
    await page.locator('#toast').innerText())
  check('空地址不产生连接', (await page.locator('#ov-state').innerText()).includes('未配置'),
    await page.locator('#ov-state').innerText())

  // 地址 + 端口分开填：地址留主机，端口填 relay 隧道端口
  await page.fill('#conn-server', '127.0.0.1')
  await page.fill('#conn-port', RP)
  await page.click('#connform button[type=submit]')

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
  check('连接成功后错误行清空', (await page.locator('#ov-error').innerText()) === '',
    await page.locator('#ov-error').innerText())
  check('无脚本错误', errs.length === 0, errs)

  await shot(page, 'client-web')
  await browser.close()
  finish()
})()

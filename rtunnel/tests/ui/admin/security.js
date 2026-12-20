// 系统 → 安全页：管理台 HTTPS 状态、插件签名公钥、接入安全等级；设备能力页显示本地页令牌。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  await p.goto(h.A + '/#/security')
  await p.waitForSelector('.sec .panel', { timeout: 20000 })
  await p.waitForTimeout(800)

  const panels = p.locator('.sec .panel')
  h.check('安全页有三个面板', (await panels.count()) === 3, await panels.count())
  const all = (await p.locator('.sec').innerText()).replace(/\s+/g, ' ')

  // 测试 relay 是 127.0.0.1 明文 HTTP：给出提示且不显示证书详情
  h.check('明文 HTTP 有提示', all.includes('管理台当前为明文 HTTP') && all.includes('明文 HTTP'),
    all.slice(0, 220))
  h.check('未启用 TLS 时显示未启用', all.includes('未启用'), all.slice(0, 260))

  // 插件签名公钥
  const psText = (await panels.nth(1).innerText()).replace(/\s+/g, ' ')
  h.check('插件签名面板显示算法与指纹', psText.includes('Ed25519') &&
    /公钥指纹/.test(psText) && /[0-9a-f]{64}/.test(psText), psText.slice(0, 260))
  const pem = await panels.nth(1).locator('.sec-pre').innerText()
  h.check('显示插件签名公钥 PEM', pem.includes('BEGIN PUBLIC KEY') && pem.includes('END PUBLIC KEY'),
    pem.slice(0, 80))
  h.check('公钥可复制下载', (await panels.nth(1).locator('button', { hasText: '复制' }).count()) >= 1 &&
    (await panels.nth(1).locator('button', { hasText: '下载公钥' }).count()) === 1, '')
  h.check('说明设备信任锚路径', psText.includes('rtunnel-agent.plugin-pub.pem'), psText.slice(0, 300))

  // 接入安全等级
  const profText = (await panels.nth(2).innerText()).replace(/\s+/g, ' ')
  h.check('接入安全等级面板显示当前等级', profText.includes('当前等级') && /·/.test(profText),
    profText.slice(0, 160))

  // 设备能力页的本地页令牌（默认隐藏，可显示/复制）
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=caps')
  await p.waitForSelector('.caps-kv', { timeout: 20000 })
  await p.waitForTimeout(800)
  const capsText = await p.locator('.caps-kv').innerText()
  h.check('能力页显示本地页令牌（默认隐藏）', capsText.includes('本地页令牌') &&
    capsText.includes('••••'), capsText.slice(0, 200))
  const showBtn = p.locator('.caps-token button', { hasText: '显示' })
  h.check('本地页令牌有显示按钮', (await showBtn.count()) === 1)
  await showBtn.click()
  await p.waitForTimeout(200)
  const tokenNow = await p.locator('.caps-token').innerText()
  h.check('点击显示后可见令牌', tokenNow.includes('uitokloc'), tokenNow.slice(0, 120))

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish('admin/security')
})().catch((e) => {
  console.error(e)
  process.exit(1)
})

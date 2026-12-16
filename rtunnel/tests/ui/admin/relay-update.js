// 系统 → relay 升级页：页面渲染、非安装布局的不可更新原因、新版本主动提示、无脚本错误。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  await p.goto(h.A + '/#/relay-update')
  await p.waitForSelector('.panel', { timeout: 20000 })
  await p.waitForTimeout(600)
  const txt = (await p.locator('.panel').first().innerText()).replace(/\s+/g, ' ')
  h.check('relay 升级页可打开', txt.includes('relay 升级') && txt.includes('当前版本'), txt.slice(0, 120))
  h.check('显示当前版本与架构', /1\.\d+\.\d+/.test(txt) && txt.includes('架构'), txt.slice(0, 200))
  h.check('非安装布局说明无法自更新',
    txt.includes('不支持自更新') && txt.includes('不是按安装布局启动'), txt.slice(0, 300))
  h.check('说明 A/B 槽与软链切换', txt.includes('a/b 槽') && txt.includes('软链'), txt.slice(0, 300))
  h.check('仓库为空时给上传入口', txt.includes('去部署页上传'), txt.slice(0, 200))

  // 上传新包（client 落盘后的目录形态）后，侧栏/顶栏/概览都应主动提示
  const pkgDir = path.join(h.T, 'files', 'packages', 'relay', '99.0.1', 'x86_64')
  fs.mkdirSync(pkgDir, { recursive: true })
  fs.writeFileSync(path.join(pkgDir, 'rtunnel-relay-99.0.1-x86_64.tar.gz'), 'fake')
  await p.goto(h.A + '/#/')
  await p.reload()
  await p.waitForSelector('.sidebar, .side', { timeout: 20000 }).catch(() => {})
  await p.waitForFunction(() => {
    const c = document.querySelector('.update-chip')
    return c && /99\.0\.1/.test(c.textContent)
  }, null, { timeout: 10000 }).catch(() => {})
  const chip = await p.locator('.update-chip').first().innerText().catch(() => '')
  h.check('顶栏出现新版本提示', /新版本 v99\.0\.1/.test(chip), chip)
  const navNew = await p.locator('.nav-new').first().innerText().catch(() => '')
  h.check('侧栏 relay 升级项出现新版本标记', navNew.includes('新版本'), navNew)
  await p.waitForSelector('.tile', { timeout: 10000 }).catch(() => {})
  const tiles = (await p.locator('.tile').allInnerTexts().catch(() => [])).join(' | ').replace(/\s+/g, ' ')
  h.check('概览待处理出现 relay 新版本', tiles.includes('relay 新版本') && tiles.includes('99.0.1'), tiles.slice(0, 200))
  await p.locator('.update-chip').first().click()
  await p.waitForSelector('.panel', { timeout: 10000 })
  await p.waitForTimeout(600)
  const upTxt = (await p.locator('.panel').first().innerText()).replace(/\s+/g, ' ')
  h.check('点击提示进入升级页并列出新版本', upTxt.includes('99.0.1') && upTxt.includes('可更新'), upTxt.slice(0, 200))

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

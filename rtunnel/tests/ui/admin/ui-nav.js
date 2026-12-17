// 全局搜索（Ctrl/⌘+K）、页签分组、概览「需要注意」。
// 三条都是导航层的能力：搜得到、看得懂分组、出问题能一步跳过去。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // ---- 设备页签：图标 + 语义分组分隔 -------------------------------------
  await h.openDevice(p, '', h.DEV)
  const tabs = await p.locator('.dev-tabs .el-tabs__item').allInnerTexts()
  h.check('页签带图标', await p.locator('.dev-tab-lbl .el-icon').count() >= tabs.length, tabs.length)
  const seps = await p.locator('.dev-tab-lbl.sep').count()
  h.check('页签按语义分组', seps >= 3, seps)

  // ---- 概览「需要注意」：用假 sysinfo 造一个快满的根分区 -----------------
  const devid = h.DEV
  await p.route('**/api/v1/agents/*/sysinfo*', async (route) => {
    const r = await route.fetch()
    let body = null
    try { body = await r.json() } catch (e) { body = null }
    const si = (body && (body.sysinfo || body)) || {}
    si.mounts = [
      { mount: '/', fstype: 'ext4', total_kb: 10 * 1024 * 1024, used_kb: 9.5 * 1024 * 1024, avail_kb: 0.5 * 1024 * 1024 },
    ]
    await route.fulfill({ response: r, body: JSON.stringify(body || { sysinfo: si }) })
  })
  await p.reload()
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.waitForTimeout(2500)
  const noteCount = await p.locator('.ov-note').count()
  h.check('概览给出「需要注意」', noteCount >= 1, noteCount)
  const noteText = noteCount ? await p.locator('.ov-note').first().innerText() : ''
  h.check('磁盘告急有明确结论', noteText.includes('磁盘') && noteText.includes('%'), noteText)
  await h.shot(p, 'ui-nav-notes')
  if (noteCount) {
    await p.locator('.ov-note').first().click()
    await p.waitForTimeout(800)
    // 存储结论现在落到插件的存储页（旧存储页签已并入插件）
    h.check('点结论跳到存储插件',
      (await p.locator('.dev-tabs .el-tabs__item.is-active').innerText()).includes('插件') &&
      new URL(p.url()).hash.includes('plugin=sysinfo-storage'), p.url())
  }
  await p.unroute('**/api/v1/agents/*/sysinfo*')

  // ---- 命令面板：Ctrl+K 搜设备 --------------------------------------------
  await p.goto(h.A + '/#/agents')
  await p.waitForSelector('.el-table__body tbody tr', { timeout: 30000 })
  await p.keyboard.press('Control+k')
  await p.waitForSelector('.cmd-dlg', { timeout: 8000 })
  h.check('Ctrl+K 打开搜索', await p.locator('.cmd-dlg').isVisible())
  h.check('空查询时给出分组标题', (await p.locator('.cmd-group').count()) >= 1,
    await p.locator('.cmd-group').allInnerTexts())
  await p.fill('.cmd-input input', devid)
  await p.waitForTimeout(500)
  await h.shot(p, 'ui-nav-cmd')
  const devHit = p.locator('.cmd-item', { hasText: devid }).first()
  h.check('搜得到设备', await devHit.count() > 0)
  await p.keyboard.press('Enter')
  await p.waitForTimeout(1500)
  h.check('回车进入设备详情', p.url().includes('/agents/' + encodeURIComponent(devid)), p.url())

  // ---- 命令面板：设备页里搜外设分组 --------------------------------------
  await p.keyboard.press('Control+k')
  await p.waitForSelector('.cmd-dlg', { timeout: 8000 })
  await p.fill('.cmd-input input', 'i2c')
  await p.waitForTimeout(500)
  const periHit = p.locator('.cmd-item', { hasText: '外设 · I2C' }).first()
  h.check('设备页里能搜到外设分组', await periHit.count() > 0,
    await p.locator('.cmd-item').allInnerTexts())
  await p.keyboard.press('Enter')
  await p.waitForTimeout(2000)
  h.check('深链带到外设插件的 I2C 分组',
    p.url().includes('tab=plugins') && p.url().includes('plugin=sysop-dev') && p.url().includes('group=i2c'), p.url())
  await p.waitForSelector('.plg-cats .el-segmented__item', { timeout: 15000 })
  const activePeri = (await p.locator('.plg-cats .el-segmented__item.is-selected').innerText()).trim()
  h.check('I2C 分组已激活', activePeri.includes('I2C'), activePeri)
  await h.shot(p, 'ui-nav-peri')

  // ---- Esc 关闭，不跳页 ---------------------------------------------------
  await p.keyboard.press('Control+k')
  await p.waitForSelector('.cmd-dlg', { timeout: 8000 })
  await p.keyboard.press('Escape')
  await p.waitForTimeout(500)
  h.check('Esc 关闭搜索', !(await p.locator('.cmd-dlg').isVisible().catch(() => false)))

  h.check('无脚本错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

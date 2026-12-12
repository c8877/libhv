const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  await p.goto(h.A + '/#/plugins', { waitUntil: 'domcontentloaded' })
  await p.waitForTimeout(3000)
  console.log('PLUGINS-PAGE', (await p.locator('.page').innerText()).replace(/\s+/g, ' ').slice(0, 220))
  await h.shot(p, 'plugins-page')
  const tabs = await p.locator('.el-tabs__item').allInnerTexts()
  console.log('TABS', tabs.slice(0, 8))
  // 仓库 tab
  for (const t of ['插件仓库', '批量部署', '设备插件']) {
    const tab = p.locator('.el-tabs__item', { hasText: t }).first()
    if (!(await tab.count())) { console.log('NO-TAB', t); continue }
    await tab.click()
    await p.waitForTimeout(1500)
    const rows = await p.locator('.plg-table tbody tr, table tbody tr').count()
    console.log('TAB', t, 'rows', rows)
    await h.shot(p, 'plugins-' + t)
  }
  console.log('ERRS', errs.length, errs.slice(0, 4))
  await b.close()
  h.finish()
})().catch(e => { console.error('THROW', e.message); process.exit(1) })

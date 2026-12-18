// 存储插件：挂载点容量 + 目录占用统计（文件管理在设备「文件」页签，插件不重复实现）。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-storage',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('#tab-sysinfo-storage').click()
  await p.waitForSelector('.plg-card', { timeout: 20000 })
  await p.waitForTimeout(1200)

  // 分组：存储（默认）+ 统计，不再有插件内的文件管理页
  const cats = (await p.locator('.plg-cats .el-segmented__item').allInnerTexts()).map((x) => x.trim())
  h.check('存储分为存储/统计两组', cats.join(',') === '存储,统计', cats)
  const firstTitle = (await p.locator('.plg-cards > .plg-card .plg-card-t').first().innerText()).trim()
  h.check('首屏第一张卡是挂载点', firstTitle === '挂载点', firstTitle)
  h.check('插件内不再重复文件管理', (await p.locator('.ft-root').count()) === 0 &&
    (await p.locator('.plg-card-t', { hasText: '文件管理' }).count()) === 0, '')

  // 挂载点容量表
  const mountCard = p.locator('.plg-card').filter({ hasText: '总量' }).first()
  await mountCard.locator('.plg-table tbody tr').first().waitFor({ timeout: 15000 })
  const rows = await mountCard.locator('.plg-table tbody tr').count()
  h.check('挂载点表有行', rows > 0, rows)
  const head = (await mountCard.locator('.plg-table thead').innerText()).replace(/\s+/g, ' ')
  h.check('挂载点表有容量与使用率列', /总量/.test(head) && /已用/.test(head) && /使用率/.test(head), head)
  h.check('使用率列是进度条', (await mountCard.locator('.plg-table .el-progress').count()) > 0, '')
  const usageTexts = (await mountCard.locator('.plg-table .el-progress__text').allInnerTexts())
    .map((x) => x.trim()).filter(Boolean)
  h.check('使用率列显示百分比文字', usageTexts.length > 0 && usageTexts.every((x) => /%$/.test(x)), usageTexts)
  h.check('使用率列不显示异常状态图标', (await mountCard.locator('.plg-table .el-progress__text svg').count()) === 0, '')
  h.check('挂载点表默认选中一行', (await mountCard.locator('.plg-table tbody tr.plg-row-sel').count()) === 1, '')
  await h.shot(p, 'storage-mounts')

  // 统计分组：目录占用保持按需扫描
  await p.locator('.plg-cats .el-segmented__item', { hasText: '统计' }).first().click()
  await p.waitForTimeout(900)
  const statTree = p.locator('.plg-card').filter({ has: p.locator('.plg-tree-bar') }).first()
  h.check('统计页有目录树未扫描状态', (await statTree.count()) === 1 &&
    (await statTree.locator('button', { hasText: '开始扫描' }).count()) > 0 &&
    (await statTree.locator('.plg-filter').count()) === 1, '')
  const statTitles = (await p.locator('.plg-cards > .plg-card .plg-card-t').allInnerTexts()).map((x) => x.trim())
  h.check('统计口径说明在最后', statTitles[statTitles.length - 1] === '统计口径', statTitles.join(','))
  await h.shot(p, 'storage-tree-idle')

  h.check('存储插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish('admin/plugin-storage')
})().catch((e) => {
  console.error(e)
  process.exit(1)
})

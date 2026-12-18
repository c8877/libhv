// 存储插件：挂载点容量 + 目录占用统计；文件管理直接复用设备详情「文件」页签的 FileManagerCard。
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

  // 分组：文件（默认）+ 统计；文件管理复用设备详情「文件」页签的 FileManagerCard
  const cats = (await p.locator('.plg-cats .el-segmented__item').allInnerTexts()).map((x) => x.trim())
  h.check('存储分为文件/统计两组', cats.join(',') === '文件,统计', cats)
  const firstTitle = (await p.locator('.plg-cards > .plg-card .plg-card-t').first().innerText()).trim()
  h.check('首屏第一张卡是挂载点', firstTitle === '挂载点', firstTitle)
  const fsCard = p.locator('.plg-card').filter({ has: p.locator('.fs-host') }).first()
  await fsCard.locator('.fs-host').waitFor({ timeout: 20000 })
  await fsCard.locator('tr[data-path="/a.txt"]').waitFor({ timeout: 20000 })
  h.check('文件页复用设备详情的同一个文件前端', (await fsCard.locator('#viewToggle').count()) === 1 &&
    (await fsCard.locator('tr[data-path="/a.txt"]').count()) === 1, '')
  const fsScroll = await fsCard.locator('.tablewrap').evaluate((el) => ({
    overflow: getComputedStyle(el).overflowY,
    over: el.scrollHeight - el.clientHeight,
  })).catch(() => null)
  h.check('嵌入文件管理不做页内二次滚动', !!fsScroll && fsScroll.overflow === 'visible' && fsScroll.over <= 2, fsScroll)
  h.check('插件内不再有独立文件树', (await p.locator('.ft-root').count()) === 0, '')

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
  // 点击挂载点行：挂载点会按 fs_root 换算成文件管理虚拟路径。
  // 测试夹具的 fs_root 是临时目录，表里的宿主挂载点都在它之外：应提示并保持当前目录，
  // 不能把宿主路径直接当虚拟路径去 open。虚拟路径换算的成功分支由 check-fs-path 单测覆盖。
  await fsCard.locator('#editPath').click()
  await fsCard.locator('#path').fill('/dir1')
  await fsCard.locator('#path').press('Enter')
  await p.waitForTimeout(600)
  h.check('文件管理可进入子目录', (await fsCard.locator('#path').inputValue()) === '/dir1', '')
  const rootIdx = await mountCard.locator('.plg-table tbody tr').evaluateAll((trs) =>
    trs.findIndex((tr) => ((tr.querySelector('td')?.innerText || '').trim() === '/')))
  h.check('挂载点表包含根挂载点', rootIdx >= 0, rootIdx)
  await mountCard.locator('.plg-table tbody tr').nth(rootIdx).locator('td').first().click()
  await p.waitForTimeout(700)
  const gotPath = await fsCard.locator('#path').inputValue()
  const warnText = await p.locator('.el-message').last().innerText().catch(() => '')
  h.check('挂载点不在文件管理根目录内时提示且不跳错目录',
    gotPath === '/dir1' && /不在文件管理根目录/.test(warnText), { gotPath, warnText })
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

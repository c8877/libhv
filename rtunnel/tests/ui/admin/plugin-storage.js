// 分区目录统计插件：挂载点容量表 + 目录树卡片。
// 不在测试机触发真实扫描（整盘遍历很重），只验证「按需扫描」的入口与筛选。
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

  // 首屏必须是数据：容量表在前，统计口径的说明放最后
  const firstTitle = (await p.locator('.plg-cards > .plg-card .plg-card-t').first().innerText()).trim()
  h.check('首屏第一张卡是挂载点', firstTitle === '挂载点', firstTitle)

  // 挂载点容量：来自 /proc/mounts + statvfs，应该有行且带使用率列
  const mountCard = p.locator('.plg-card').filter({ hasText: '总量' }).first()
  await mountCard.locator('.plg-table tbody tr').first().waitFor({ timeout: 15000 })
  const rows = await mountCard.locator('.plg-table tbody tr').count()
  h.check('挂载点表有行', rows > 0, rows)
  const head = (await mountCard.locator('.plg-table thead').innerText()).replace(/\s+/g, ' ')
  h.check('挂载点表有容量与使用率列', /总量/.test(head) && /已用/.test(head) && /使用率/.test(head), head)
  h.check('使用率列是进度条', (await mountCard.locator('.plg-table .el-progress').count()) > 0, '')
  const selRow = mountCard.locator('.plg-table tbody tr.plg-row-sel')
  h.check('挂载点表默认选中一行', (await selRow.count()) === 1, '')
  await h.shot(p, 'storage-mounts')

  // 目录树：懒加载，未点「开始扫描」前不应发起 tree 请求
  // 「使用说明」卡片的正文里也有“目录占用”，必须按工具栏特征定位树卡片
  const treeCard = p.locator('.plg-card').filter({ has: p.locator('.plg-tree-bar') }).first()
  h.check('目录树未开始时显示开始扫描', (await treeCard.locator('button', { hasText: '开始扫描' }).count()) > 0, '')
  h.check('目录树有挂载点下拉', (await treeCard.locator('.plg-filter').count()) > 0, '')
  const select = treeCard.locator('.plg-filter').first()
  await select.click()
  await p.waitForTimeout(400)
  const opts = await p.locator('.el-select-dropdown__item:visible').allInnerTexts()
  h.check('挂载点下拉有可选项', opts.length > 0, opts.slice(0, 4).join(','))
  await p.keyboard.press('Escape')
  await p.waitForTimeout(300)

  const bar = (await treeCard.innerText()).replace(/\s+/g, ' ')
  h.check('未开始时显示未扫描状态', /未扫描/.test(bar), bar.slice(0, 80))
  h.check('未开始时只有一个挂载点下拉', (await treeCard.locator('.plg-filter').count()) === 1, '')
  h.check('目录树未开始时没有行', (await treeCard.locator('.plg-table tbody tr').count()) === 0, '')
  await h.shot(p, 'storage-tree-idle')
  const titles = (await p.locator('.plg-cards > .plg-card .plg-card-t').allInnerTexts()).map((x) => x.trim())
  h.check('统计口径说明在最后', titles[titles.length - 1] === '统计口径', titles.join(','))

  h.check('分区统计插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish('admin/plugin-storage')
})().catch((e) => {
  console.error(e)
  process.exit(1)
})

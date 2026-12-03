// 设备列表批量操作 / URL 状态 / 页大小
//
// 覆盖：
//  - 选择列勾选后出现批量条，计数正确
//  - 导出 CSV、分发跳转带 devids
//  - 筛选/排序/页大小写进 URL，直接打开带参数的地址能还原
//  - 批量下线接口逐台回结果（用不存在的设备，避免踢掉后面的用例依赖）
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { ctx, page, errs } = await h.openPage(b)
  await h.login(page)

  // ---------------------------------------------------------------- 选择与批量条
  await page.goto(h.A + '/#/agents')
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 30000 })
  await page.waitForTimeout(600)

  const boxes = page.locator('.el-table__body tbody tr .el-checkbox')
  h.check('列表有选择列', (await boxes.count()) >= 2, await boxes.count())

  await boxes.nth(0).click()
  await page.waitForSelector('.selbar', { timeout: 5000 })
  h.check('勾选一台出现批量条', (await page.locator('.selbar').innerText()).includes('已选 1 台'))
  await boxes.nth(1).click()
  await page.waitForTimeout(300)
  h.check('勾选两台计数更新', (await page.locator('.selcount').innerText()).trim() === '已选 2 台',
    await page.locator('.selcount').innerText())
  h.check('批量条不挤掉表格（仍在列表页）', page.url().includes('/agents'), page.url())

  await h.shot(page, 'batch-selected')

  // 导出 CSV：文件名带日期，内容首行是表头
  const [dl] = await Promise.all([
    page.waitForEvent('download', { timeout: 8000 }),
    page.locator('.selbar button', { hasText: '导出 CSV' }).click(),
  ])
  h.check('导出文件名带日期', /^devices-\d{4}-\d{2}-\d{2}\.csv$/.test(dl.suggestedFilename()), dl.suggestedFilename())
  const csvPath = await dl.path()
  const csv = require('fs').readFileSync(csvPath, 'utf8')
  h.check('导出内容含表头与两台设备',
    csv.includes('devid,name,ip,version,online,last_seen_ms') &&
    csv.includes(h.DEV) && csv.includes(h.DEV2), csv.slice(0, 120))

  // 分发跳转带 devids
  await page.locator('.selbar button', { hasText: '分发' }).click()
  await page.waitForURL(/\/distribute\?/, { timeout: 8000 })
  const du = new URL(page.url())
  const devids = new URLSearchParams(du.hash.split('?')[1] || '').get('devids') || ''
  h.check('分发跳转带设备列表', devids.split(',').sort().join(',') === [h.DEV, h.DEV2].sort().join(','), devids)

  // 进设备选择后预选已生效（带一个存在的文件）
  await page.goto(h.A + '/#/distribute?file=a.txt&devids=' + h.DEV + ',' + h.DEV2)
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  await page.waitForTimeout(800)
  const selText = (await page.locator('.panel-head .muted').innerText()).trim()
  h.check('分发页预选带入', selText.includes('已选 2'), selText)
  h.check('分发页勾选状态可见', (await page.locator('.el-table__body .el-checkbox.is-checked').count()) === 2,
    await page.locator('.el-table__body .el-checkbox.is-checked').count())
  await h.shot(page, 'batch-distribute')

  // ---------------------------------------------------------------- URL 状态
  await page.goto(h.A + '/#/agents?status=online&q=' + h.DEV + '&per=50')
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  await page.waitForTimeout(600)
  h.check('URL 还原搜索词', (await page.locator('.search input').inputValue()) === h.DEV)
  h.check('URL 还原在线筛选',
    (await page.locator('.filters .el-radio-button.is-active').innerText()).includes('在线'),
    await page.locator('.filters .el-radio-button.is-active').innerText())
  // Element 的中文文案是「50条/页」，英文是 50/page，只认数字
  h.check('URL 还原页大小', (await page.locator('.el-pagination .el-select__wrapper').innerText()).includes('50'),
    await page.locator('.el-pagination .el-select__wrapper').innerText())

  // 改筛选写回 URL
  await page.locator('.filters .el-radio-button', { hasText: '全部' }).click()
  await page.waitForTimeout(600)
  const query = new URL(page.url()).hash.split('?')[1] || ''
  h.check('改筛选后 URL 去掉 status', !query.includes('status='), query)
  h.check('搜索词仍在 URL', query.includes('q=' + h.DEV), query)

  // 页大小改成 100 也写回 URL
  await page.locator('.el-pagination .el-select__wrapper').click()
  await page.locator('.el-select-dropdown__item', { hasText: '100' }).first().click()
  await page.waitForTimeout(600)
  h.check('改页大小写回 URL', (new URL(page.url()).hash.split('?')[1] || '').includes('per=100'),
    new URL(page.url()).hash)

  // 刷新后仍是 100
  await page.reload()
  await page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  await page.waitForTimeout(600)
  h.check('刷新后页大小保持', (await page.locator('.el-pagination .el-select__wrapper').innerText()).includes('100'))

  // ---------------------------------------------------------------- 批量下线接口
  const r = await page.evaluate(async (dev) => {
    const resp = await fetch('/api/v1/agents/batch-kick', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'X-Requested-With': 'fetch' },
      body: JSON.stringify({ devids: ['ghost-a', 'ghost-b'] }),
    })
    return { code: resp.status, body: await resp.json() }
  }, h.DEV)
  h.check('批量下线返回 200', r.code === 200, r.code)
  h.check('逐台回结果且不误报成功',
    r.body.total === 2 && r.body.ok === 0 && r.body.failed === 2 &&
    r.body.items.length === 2 && r.body.items.every((x) => !x.ok && x.error === '设备不在线'),
    r.body)

  // 空数组要 400，而不是悄悄成功
  const bad = await page.evaluate(async () => {
    const resp = await fetch('/api/v1/agents/batch-kick', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'X-Requested-With': 'fetch' },
      body: JSON.stringify({ devids: [] }),
    })
    return resp.status
  })
  h.check('空设备列表被拒绝', bad === 400, bad)

  await ctx.close()

  // ---------------------------------------------------------------- 手机
  const m = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await h.login(m.page)
  await m.page.goto(h.A + '/#/agents')
  await m.page.waitForSelector('.el-table__body tbody tr', { timeout: 20000 })
  await m.page.locator('.el-table__body tbody tr .el-checkbox').first().click()
  await m.page.waitForSelector('.selbar', { timeout: 5000 })
  const overflow = await m.page.evaluate(() => document.documentElement.scrollWidth - window.innerWidth)
  h.check('手机批量条不撑出横向滚动', overflow <= 0, overflow)
  await h.shot(m.page, 'batch-phone')
  await m.ctx.close()

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

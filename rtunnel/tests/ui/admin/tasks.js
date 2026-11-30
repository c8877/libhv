// 任务页：统一列表（文件/OTA/中继/部署）、kind 过滤、详情与事件
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  // 浏览器会话内调 API（带上登录 Cookie）
  const api = (path, opts) => p.evaluate(async ([path, opts]) => {
    const r = await fetch(path, Object.assign({ headers: { 'Content-Type': 'application/json' } }, opts || {}))
    return { status: r.status, body: await r.json().catch(() => null) }
  }, [path, opts])

  await p.goto(h.A + '/#/tasks')
  await p.waitForSelector('.panel', { timeout: 20000 })
  await p.waitForTimeout(800)

  h.check('打开任务页', p.url().endsWith('/tasks'), p.url())
  const kinds = await p.locator('.panel-head .el-select .el-select__wrapper').first().innerText()
  h.check('有类型筛选', /全部类型/.test(kinds), kinds)
  const tabs = await p.locator('.el-tabs__item').allInnerTexts()
  h.check('状态 tab', tabs.length === 5 && tabs[0].includes('全部') && tabs[3].includes('失败'), tabs)
  // 播种数据里有 5 条（file/ota），首屏应能列出来；空态在「部署」过滤里验证
  h.check('初始加载列表', (await p.locator('.el-table__row:visible').count()) >= 1)

  // 造一条文件分发任务
  const created = await api('/api/v1/distributions', {
    method: 'POST',
    body: JSON.stringify({
      file: 'a.txt', devids: ['uitest'], dir: 'dir1', kind: 'file', force: true,
      deadline_at_ms: Date.now() + 3600 * 1000,
    }),
  })
  h.check('创建分发任务', created.status === 200 || created.status === 202, created)

  await p.waitForTimeout(2500)
  await p.locator('.panel-head button', { hasText: '刷新' }).click()
  await p.waitForTimeout(1200)
  let rows = await p.locator('.el-table__row:visible').count()
  h.check('列表出现任务', rows >= 1, rows)
  const first = await p.locator('.el-table__row:visible').first().innerText()
  h.check('行内容含文件与目标', /a\.txt/.test(first) && /uitest/.test(first), first.replace(/\n/g, ' '))
  h.check('行类型标为文件', /文件/.test(first), first.replace(/\n/g, ' '))

  // 汇总接口与列表一致
  const sum = await api('/api/v1/tasks/summary')
  h.check('汇总可用', sum.status === 200 && Number(sum.body.all) >= 1, sum)

  // 详情：事件面板 + 返回
  await p.locator('.el-table__row:visible').first().locator('button', { hasText: '详情' }).click()
  await p.waitForTimeout(1500)
  h.check('进入详情', /\/tasks\/\d+$/.test(p.url()), p.url())
  const detail = await p.locator('.panel').first().innerText()
  h.check('详情显示文件名', /a\.txt/.test(detail), detail.slice(0, 80))
  h.check('详情有事件面板', (await p.locator('.panel-head', { hasText: '事件' }).count()) === 1)
  await p.locator('button', { hasText: '← 任务列表' }).click()
  await p.waitForTimeout(800)

  // 类型过滤：部署作业下看不到文件任务，切回全部又出现
  await p.locator('.panel-head .el-select').first().click()
  await p.waitForTimeout(300)
  await p.locator('.el-select-dropdown__item', { hasText: '部署作业' }).click()
  await p.waitForTimeout(1200)
  h.check('部署过滤后为空', (await p.locator('.el-table__row:visible').count()) === 0)

  await p.locator('.panel-head .el-select').first().click()
  await p.waitForTimeout(300)
  await p.locator('.el-select-dropdown__item', { hasText: '全部类型' }).click()
  await p.waitForTimeout(1200)
  h.check('切回全部又有任务', (await p.locator('.el-table__row:visible').count()) >= 1)

  // 搜索
  await p.locator('.panel-head .search input').fill('a.txt')
  await p.waitForTimeout(900)
  h.check('搜索命中', (await p.locator('.el-table__row:visible').count()) >= 1)
  await p.locator('.panel-head .search input').fill('no-such-file')
  await p.waitForTimeout(900)
  h.check('搜索无结果', (await p.locator('.el-table__row:visible').count()) === 0)

  h.check('无脚本错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

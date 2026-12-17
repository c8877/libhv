// 设备页 hash 导航：主页签 / 运维分组 / 外设分组 / 网络与监控子页 / 文件目录 / 局域网场景。
// 每一层都进入 URL，前进后退能按层回退；深链刷新能落回原状态。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const base = h.A + '/#/agents/' + encodeURIComponent(h.DEV)
  const hash = () => p.evaluate(() => decodeURIComponent(location.hash))
  const active = (sel) => p.locator(sel).first().innerText().catch(() => '')
  const go = async (qs) => {
    await p.goto(base + qs, { waitUntil: 'domcontentloaded' })
    await p.waitForSelector('.dev-tabs', { timeout: 30000 })
    await p.waitForTimeout(1600)
  }
  const back = async (ms = 1200) => { await p.goBack(); await p.waitForTimeout(ms) }
  const forward = async (ms = 1200) => { await p.goForward(); await p.waitForTimeout(ms) }

  // ---- 深链：旧的 sysop 链接改写到插件页 --------------------------------
  await go('?tab=sysop&cat=fw')
  h.check('旧深链落到插件的安全插件',
    (await active('.dev-tabs .el-tabs__item.is-active')).includes('插件') &&
    (await active('.plg-plugins .el-tabs__item.is-active')).includes('安全'), await hash())
  h.check('深链分组已加载内容',
    (await p.locator('.plg-card-t', { hasText: '防火墙' }).count()) > 0)

  // ---- 主 tab：每层一次 push -------------------------------------------
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '文件' }).first().click()
  await p.waitForTimeout(900)
  h.check('切主 tab 写入 URL', (await hash()).includes('tab=file') &&
    (await active('.dev-tabs .el-tabs__item.is-active')).includes('文件'), await hash())

  await back()
  h.check('后退回到插件/安全',
    (await hash()).includes('plugin=sysop-sec') &&
    (await active('.dev-tabs .el-tabs__item.is-active')).includes('插件') &&
    (await active('.plg-plugins .el-tabs__item.is-active')).includes('安全'), await hash())

  // ---- 插件内分组：push 而不是 replace ----------------------------------
  await p.locator('.plg-cats .el-segmented__item', { hasText: '账号' }).first().click()
  await p.waitForTimeout(900)
  h.check('切插件分组写入 URL', (await hash()).includes('group=users'), await hash())

  await back()
  h.check('后退恢复上一分组', !(await hash()).includes('group=') &&
    (await active('.plg-cats .el-segmented__item.is-selected')).includes('防火墙'), await hash())

  await forward()
  h.check('前进恢复下一分组', (await hash()).includes('group=users') &&
    (await active('.plg-cats .el-segmented__item.is-selected')).includes('账号'), await hash())
  h.check('前进后分组内容已加载',
    (await p.locator('.plg-card-t', { hasText: '账号' }).count()) > 0)

  // ---- 外设插件分组 -----------------------------------------------------
  await go('?tab=sysop&cat=dev&peri=i2c')
  h.check('外设深链恢复 I2C 插件分组',
    (await active('.plg-plugins .el-tabs__item.is-active')).includes('外设') &&
    (await active('.plg-cats .el-segmented__item.is-selected')).includes('I2C'), await hash())

  await p.locator('.plg-cats .el-segmented__item', { hasText: 'GPIO' }).first().click()
  await p.waitForTimeout(900)
  h.check('外设分组写入 URL', (await hash()).includes('group=gpio'), await hash())

  await back()
  h.check('后退恢复 I2C', (await hash()).includes('group=i2c') &&
    (await active('.plg-cats .el-segmented__item.is-selected')).includes('I2C'), await hash())

  // ---- 旧「网络」页签：改写到快照插件 -----------------------------------
  await go('?tab=net&sub=tcp')
  h.check('旧网络深链落到网络插件',
    (await hash()).includes('plugin=sysinfo-net') &&
    (await active('.plg-plugins .el-tabs__item.is-active')).includes('网络'), await hash())
  h.check('网络已加载连接表',
    (await p.locator('.plg-card-t', { hasText: '连接' }).count()) > 0)

  // ---- 旧监控页签：改写到监控插件 -----------------------------------
  await go('?tab=monitor')
  h.check('旧监控深链落到监控插件',
    (await hash()).includes('plugin=sysinfo-metrics') &&
    (await active('.plg-plugins .el-tabs__item.is-active')).includes('监控'), await hash())
  await p.locator('.plg-cats .el-segmented__item', { hasText: '采样配置' }).first().click()
  await p.waitForTimeout(900)
  h.check('插件内采样分组写入 URL', (await hash()).includes('group=config'), await hash())

  await back(1500)
  h.check('后退回到采样曲线分组', !(await hash()).includes('group=config') &&
    (await active('.plg-cats .el-segmented__item.is-selected')).includes('采样曲线'), await hash())

  // ---- 文件目录 ---------------------------------------------------------
  await go('?tab=file')
  await p.evaluate((id) => {
    location.hash = '#/agents/' + encodeURIComponent(id) + '?tab=file&path=%2Fdir1'
  }, h.DEV)
  const crumbOf = () => p.evaluate(() => {
    const root = document.querySelector('.fs-host > div')
    const sr = root && root.shadowRoot
    const c = sr && sr.querySelector('.crumb')
    return c ? c.textContent.replace(/\s+/g, ' ').trim() : ''
  })
  await p.waitForFunction(() => {
    const root = document.querySelector('.fs-host > div')
    const sr = root && root.shadowRoot
    const c = sr && sr.querySelector('.crumb')
    return !!c && c.textContent.includes('dir1')
  }, null, { timeout: 30000 }).catch(() => {})
  h.check('文件目录写进 URL', (await hash()).includes('path=') && (await crumbOf()).includes('dir1'),
    await hash() + ' | ' + (await crumbOf()))
  await back(1500)
  h.check('后退回到文件根目录', !(await hash()).includes('path=') && (await crumbOf()) === '根目录',
    await hash() + ' | ' + (await crumbOf()))

  // 从界面进目录：切到列表视图（树形单击是展开），点目录名，URL 也要跟上
  if ((await p.locator('#viewToggle').getAttribute('aria-label')) === '切换为列表视图') {
    await p.locator('#viewToggle').click()
    await p.waitForTimeout(700)
  }
  await p.locator('tbody tr[data-path="/dir1"] .nm').click()
  await p.waitForFunction(() => decodeURIComponent(location.hash).includes('path='), null, { timeout: 15000 }).catch(() => {})
  await p.waitForTimeout(600)
  h.check('进入目录写进 URL', (await hash()).includes('path=') && (await crumbOf()).includes('dir1'),
    await hash() + ' | ' + (await crumbOf()))
  await back(1500)
  h.check('再后退回到根目录', (await crumbOf()) === '根目录', await crumbOf())

  // ---- 旧局域网深链：改写到两个局域网插件 ------------------------------
  await go('?tab=lan')
  await p.waitForSelector('.plg-card', { timeout: 20000 })
  h.check('旧局域网链接落到发现插件', (await hash()).includes('plugin=lan-scan') &&
    (await active('.plg-plugins .el-tabs__item.is-active')).includes('局域网'), await hash())

  await p.evaluate((id) => {
    location.hash = '#/agents/' + encodeURIComponent(id) + '?tab=lan&sub=ports'
  }, h.DEV)
  await p.waitForTimeout(1500)
  h.check('局域网扫描场景落到 nmap 插件（单页作业台）',
    (await hash()).includes('plugin=lan-nmap') &&
    (await active('.plg-plugins .el-tabs__item.is-active')).includes('nmap') &&
    (await p.locator('.plg-card-t', { hasText: 'nmap 扫描' }).count()) > 0, await hash())

  // ---- 非法层级要纠正，不能停在空白页 ----------------------------------
  await p.goto(base + '?tab=nope&cat=nope&peri=nope', { waitUntil: 'domcontentloaded' })
  await p.reload({ waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.waitForTimeout(1600)
  h.check('非法页签被纠正', !(await hash()).includes('tab=') &&
    (await active('.dev-tabs .el-tabs__item.is-active')).includes('概览'), await hash())

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

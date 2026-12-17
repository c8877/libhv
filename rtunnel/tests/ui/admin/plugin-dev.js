// 外设插件：分组齐全、GPIO/I2C 的筛选下拉可用、写表单有字段校验。
// 测试机不一定有 gpiochip / i2cdetect，所以只验证「能操作」，不假设一定有数据。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-dev',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('.plg-plugins .el-tabs__item', { hasText: '外设' }).first().click()
  await p.waitForSelector('.plg-card', { timeout: 20000 })
  await p.waitForTimeout(900)

  // 分组必须与旧界面能力对齐，缺一组就是功能丢失
  const tabs = (await p.locator('.plg-cats .el-segmented__item').allInnerTexts()).map((x) => x.trim())
  for (const g of ['USB', 'GPIO', 'Wi-Fi', '4G', '蓝牙', 'I2C', 'SPI', '串口']) {
    h.check('外设有 ' + g + ' 分组', tabs.includes(g), tabs.join(','))
  }

  // GPIO：引脚表带芯片筛选，写表单改为抽屉（点入口打开，仍做必填校验）
  await p.locator('.plg-cats .el-segmented__item', { hasText: 'GPIO' }).first().click()
  await p.waitForTimeout(700)
  const gpioTable = p.locator('.plg-card').filter({ hasText: 'GPIO 引脚' }).first()
  h.check('GPIO 引脚表有芯片筛选', (await gpioTable.locator('.plg-filter').count()) > 0, '')
  const apply = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '设置引脚' }) }).first()
  h.check('GPIO 写表单改为抽屉入口', (await apply.locator('.plg-drawer-entry button').count()) === 1, '')
  await apply.locator('.plg-drawer-entry button').first().click()
  await p.waitForSelector('.plg-form-drawer:visible', { timeout: 8000 })
  const gpioDrawer = p.locator('.plg-form-drawer:visible')
  const labels = (await gpioDrawer.locator('.el-form-item__label').allInnerTexts()).map((x) => x.trim())
  h.check('GPIO 写表单有方向/电平/驱动',
    labels.includes('方向') && labels.includes('电平') && labels.includes('驱动'), labels.join(','))
  // 编号为空直接提交应被校验拦住（不发请求）
  await gpioDrawer.locator('button', { hasText: '申请并设置' }).click()
  await p.waitForTimeout(400)
  const err = (await gpioDrawer.locator('.el-form-item__error').first().innerText().catch(() => '')).trim()
  h.check('GPIO 编号必填有行内校验', err.length > 0, err)
  await gpioDrawer.scrollIntoViewIfNeeded()
  await h.shot(p, 'gpio-form')
  await p.keyboard.press('Escape')
  await p.waitForTimeout(400)

  // I2C：选中总线后才扫描地址（不再在扫描卡上挂总线下拉，也不自动触发）
  await p.locator('.plg-cats .el-segmented__item', { hasText: 'I2C' }).first().click()
  await p.waitForTimeout(1100)
  const busCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: /^总线$/ }) }).first()
  const scan = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '地址扫描' }) }).first()
  h.check('I2C 扫描卡不再挂筛选下拉', (await scan.locator('.plg-filter').count()) === 0, '')
  h.check('I2C 未选总线时提示先选择', /选择一条总线/.test(await scan.innerText()), (await scan.innerText()).slice(0, 90))
  const busRows = await busCard.locator('.plg-table tbody tr').count()
  if (busRows > 0) {
    await busCard.locator('.plg-table tbody tr').first().locator('td').first().click()
    await p.waitForTimeout(1200)
    h.check('I2C 选中总线后可扫描', /tty|i2c|地址|没有从机|未检测到|i2cdetect|扫描/.test((await scan.innerText()).replace(/\s+/g, ' ')),
      (await scan.innerText()).slice(0, 100))
  } else {
    h.skip('I2C 选中总线后可扫描', '测试机没有 I2C 总线')
  }

  // Wi-Fi：没有硬件时是空态而不是红条报错（同 4G/蓝牙）；连接表单在抽屉里
  await p.locator('.plg-cats .el-segmented__item', { hasText: 'Wi-Fi' }).first().click()
  await p.waitForTimeout(1200)
  const wifiAlerts = await p.locator('.plg-card .el-alert__title').count()
  h.check('Wi-Fi 无硬件不报错', wifiAlerts === 0, wifiAlerts)
  const connect = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '连接 Wi-Fi' }) }).first()
  h.check('Wi-Fi 连接改为抽屉入口', (await connect.locator('.plg-drawer-entry button').count()) === 1, '')
  await connect.locator('.plg-drawer-entry button').first().click()
  await p.waitForSelector('.plg-form-drawer:visible', { timeout: 8000 })
  h.check('Wi-Fi 抽屉里是连接表单', (await p.locator('.plg-form-drawer:visible .el-form').count()) === 1, '')
  await p.keyboard.press('Escape')
  await p.waitForTimeout(400)

  // 串口：控制台卡片要有端口筛选、波特率与连接按钮（真机才有端口）
  await p.locator('.plg-cats .el-segmented__item', { hasText: '串口' }).first().click()
  await p.waitForTimeout(900)
  const serial = p.locator('.plg-card').filter({ hasText: '串口控制台' }).first()
  h.check('串口控制台有端口筛选', (await serial.locator('.plg-filter').count()) > 0, '')
  h.check('串口控制台有连接按钮', (await serial.locator('button', { hasText: '连接' }).count()) > 0, '')
  const baud = (await serial.innerText()).replace(/\s+/g, ' ')
  h.check('串口控制台显示波特率', /115200/.test(baud), baud.slice(0, 60))
  await serial.scrollIntoViewIfNeeded()
  await h.shot(p, 'serial-console')

  h.check('外设插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

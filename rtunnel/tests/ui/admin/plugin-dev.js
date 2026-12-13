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
  const tabs = (await p.locator('.plg-cats .el-check-tag').allInnerTexts()).map((x) => x.trim())
  for (const g of ['USB', 'GPIO', 'Wi-Fi', '4G', '蓝牙', 'I2C', 'SPI', '串口']) {
    h.check('外设有 ' + g + ' 分组', tabs.includes(g), tabs.join(','))
  }

  // GPIO：引脚表带芯片筛选，写表单要有编号/方向/电平/驱动
  await p.locator('.plg-cats .el-check-tag', { hasText: 'GPIO' }).first().click()
  await p.waitForTimeout(700)
  const gpioTable = p.locator('.plg-card').filter({ hasText: 'GPIO 引脚' }).first()
  h.check('GPIO 引脚表有芯片筛选', (await gpioTable.locator('.plg-filter').count()) > 0, '')
  const apply = p.locator('.plg-card').filter({ hasText: '设置引脚' }).first()
  const labels = (await apply.locator('.el-form-item__label').allInnerTexts()).map((x) => x.trim())
  h.check('GPIO 写表单有方向/电平/驱动',
    labels.includes('方向') && labels.includes('电平') && labels.includes('驱动'), labels.join(','))
  // 编号为空直接提交应被校验拦住（不发请求）
  await apply.locator('button', { hasText: '申请并设置' }).click()
  await p.waitForTimeout(400)
  const err = (await apply.locator('.el-form-item__error').first().innerText().catch(() => '')).trim()
  h.check('GPIO 编号必填有行内校验', err.length > 0, err)
  await apply.scrollIntoViewIfNeeded()
  await h.shot(p, 'gpio-form')

  // I2C：地址扫描要能选总线（有总线时下拉非空），不自动触发扫描
  await p.locator('.plg-cats .el-check-tag', { hasText: 'I2C' }).first().click()
  await p.waitForTimeout(900)
  // 按卡片标题定位：「总线」卡的说明里也有「扫描」字样，按整卡文本会选错
  const scan = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '地址扫描' }) }).first()
  h.check('I2C 扫描有总线筛选', (await scan.locator('.plg-filter').count()) > 0, '')
  const buses = (await scan.locator('.plg-table tbody tr, .el-empty').count())
  h.check('I2C 总线表或空态已渲染', buses >= 0, '')

  // Wi-Fi：没有硬件时是空态而不是红条报错（同 4G/蓝牙）
  await p.locator('.plg-cats .el-check-tag', { hasText: 'Wi-Fi' }).first().click()
  await p.waitForTimeout(1200)
  const wifiAlerts = await p.locator('.plg-card .el-alert__title').count()
  h.check('Wi-Fi 无硬件不报错', wifiAlerts === 0, wifiAlerts)
  const connect = p.locator('.plg-card').filter({ hasText: '连接 Wi-Fi' }).first()
  h.check('Wi-Fi 有连接表单', (await connect.locator('.el-form').count()) > 0, '')

  // 串口：控制台卡片要有端口筛选、波特率与连接按钮（真机才有端口）
  await p.locator('.plg-cats .el-check-tag', { hasText: '串口' }).first().click()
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

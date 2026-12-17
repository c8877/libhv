// 设备管理 / 外设：概览快捷入口落到插件、主机信息、外设分组与标注。
// 系统运维页签已退役，功能全部由 sysop-* 插件承载。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV))
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.waitForTimeout(1200)

  // 概览底部的常用操作：设备管理 / 诊断 / 外设调试 都落到插件页
  const quick = p.locator('.ov-quick')
  h.check('概览有常用操作', await quick.isVisible(), await quick.count())
  const quickText = (await quick.innerText()).replace(/\n/g, ' ')
  h.check('常用操作含设备管理、诊断与外设',
    quickText.includes('设备管理') && quickText.includes('诊断') && quickText.includes('外设调试'), quickText)

  await quick.locator('button', { hasText: '外设调试' }).click()
  await p.waitForTimeout(1800)
  h.check('外设调试落到插件页的外设插件',
    p.url().includes('tab=plugins') && p.url().includes('plugin=sysop-dev'), p.url())
  h.check('外设调试选中串口分组', p.url().includes('group=serial'), p.url())
  const cats = (await p.locator('.plg-cats .el-segmented__item').allInnerTexts()).map((x) => x.trim())
  h.check('外设分组齐全',
    ['串口', 'GPIO', 'USB', 'Wi-Fi', '4G', '蓝牙', 'I2C', 'SPI'].every((x) => cats.includes(x)), cats.join(','))
  await h.shot(p, 'device-mgmt-serial')

  // 串口：流式控制台
  const serialCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '串口控制台' }) }).first()
  h.check('串口控制台卡片可见', await serialCard.isVisible())
  h.check('串口有连接按钮', (await serialCard.locator('button', { hasText: '连接' }).count()) > 0)

  // GPIO：行内电平和标注（名称/备注走管理端元数据）
  await p.locator('.plg-cats .el-segmented__item', { hasText: 'GPIO' }).first().click()
  await p.waitForTimeout(1500)
  const gpio = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: 'GPIO 引脚' }) }).first()
  // 测试机可能没有 /dev/gpiochip*：这时应该是清楚的空态，而不是一张没有内容的表
  const gpioRows = await gpio.locator('.plg-table tbody tr').count()
  const gpioText = (await gpio.innerText()).replace(/\s+/g, ' ')
  h.check('GPIO 表有引脚行或明确空态', gpioRows > 0 || /选择芯片|没有|未检测到/.test(gpioText),
    gpioRows + ' | ' + gpioText.slice(0, 80))
  const mark = gpio.locator('.plg-table tbody tr button', { hasText: '标注' }).first()
  if (await mark.count()) {
    await mark.click()
    await p.waitForSelector('.plg-meta-dlg:visible', { timeout: 5000 })
    h.check('标注弹窗由插件卡片打开',
      (await p.locator('.plg-meta-dlg').innerText()).includes('名称与备注'))
    await p.locator('.plg-meta-dlg button', { hasText: '取消' }).click()
    await p.waitForTimeout(300)
  }
  await h.shot(p, 'device-mgmt-gpio')

  // USB / Wi-Fi / 4G / 蓝牙：确认各自的表或表单在
  const goCat = async (name) => {
    await p.locator('.plg-cats .el-segmented__item', { hasText: name }).first().click()
    await p.waitForTimeout(900)
  }
  await goCat('USB')
  h.check('USB 表含 VID/PID', (await p.locator('.plg-view').innerText()).includes('VID'))
  await goCat('Wi-Fi')
  const wifi = (await p.locator('.plg-view').innerText()).replace(/\n/g, ' ')
  h.check('Wi-Fi 有扫描与连接表单', wifi.includes('扫描') && wifi.includes('连接'), wifi.slice(0, 300))
  await h.shot(p, 'device-mgmt-wifi')
  await goCat('4G')
  const m4 = (await p.locator('.plg-view').innerText()).replace(/\n/g, ' ')
  h.check('4G 有 APN 拨号配置', m4.includes('APN') && m4.includes('拨号'), m4.slice(0, 300))
  await h.shot(p, 'device-mgmt-4g')
  await goCat('蓝牙')
  const ble = (await p.locator('.plg-view').innerText()).replace(/\n/g, ' ')
  h.check('蓝牙有适配器与扫描', ble.includes('适配器') && ble.includes('扫描'), ble.slice(0, 300))
  await h.shot(p, 'device-mgmt-ble')

  // 设备管理：主机信息与时钟
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-host', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card', { timeout: 20000 })
  await p.waitForTimeout(1500)
  const dp = (await p.locator('.plg-view').innerText()).replace(/\n/g, ' ')
  h.check('设备管理显示主机名与内核', dp.includes('主机名') && dp.includes('内核'), dp.slice(0, 250))
  h.check('设备管理显示时区与 RTC', dp.includes('时区') && dp.includes('RTC'), dp.slice(0, 250))
  h.check('设备管理可改主机名与时间',
    (await p.locator('.plg-card-t', { hasText: '修改主机名' }).count()) > 0 &&
    (await p.locator('.plg-card-t', { hasText: '设置时间' }).count()) > 0)
  await h.shot(p, 'device-mgmt')

  // 390px：主机与外设分组都不能出现页面级横向滚动
  await p.setViewportSize({ width: 390, height: 844 })
  await p.waitForTimeout(800)
  const noOverflowHost = await p.evaluate(() =>
    document.documentElement.scrollWidth <= window.innerWidth + 1)
  h.check('手机：主机分组无横向溢出', noOverflowHost,
    await p.evaluate(() => [document.documentElement.scrollWidth, window.innerWidth]))
  await h.shot(p, 'device-mgmt-mobile-host')

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-dev&group=wifi',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card', { timeout: 20000 })
  await p.waitForTimeout(1000)
  const noOverflowPeri = await p.evaluate(() =>
    document.documentElement.scrollWidth <= window.innerWidth + 1)
  h.check('手机：外设分组无横向溢出', noOverflowPeri,
    await p.evaluate(() => [document.documentElement.scrollWidth, window.innerWidth]))
  await h.shot(p, 'device-mgmt-mobile-peri')

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

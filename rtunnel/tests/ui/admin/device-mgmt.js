// 设备管理 / 外设：概览快捷入口、主机与时间卡片、I2C/SPI/串口清单
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV))
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.waitForTimeout(1200)

  // 概览底部的常用操作：能直接跳到对应 tab，外设调试要落到系统运维的外设组
  const quick = p.locator('.ov-quick')
  h.check('概览有常用操作', await quick.isVisible(), await quick.count())
  const quickText = (await quick.innerText()).replace(/\n/g, ' ')
  h.check('常用操作含设备管理与外设',
    quickText.includes('设备管理') && quickText.includes('外设调试'), quickText)
  await quick.locator('button', { hasText: '外设调试' }).click()
  await p.waitForTimeout(1000)
  h.check('外设调试跳到系统运维', (await p.locator('.dev-tabs .el-tabs__item.is-active').innerText()).includes('系统运维'))
  h.check('外设调试选中外设组', (await p.locator('.sysop-cats > .el-tabs__header .el-tabs__item.is-active').innerText()).includes('外设'))

  // 串口清单来自 agent 的 allow_tty（harness 起两个 PTY）
  await p.waitForTimeout(1200)
  const periph = (await p.locator('.sysop').innerText()).replace(/\n/g, ' | ')
  h.check('外设页有串口清单', periph.includes('串口') && periph.includes('/dev/pts'), periph.slice(0, 400))
  h.check('外设概览标出检测结果', periph.includes('硬件概览') && periph.includes('已检测'), periph.slice(0, 400))

  const inPeri = (name) => p.locator('.peri-tabs .el-tabs__item', { hasText: name }).first()
  await h.shot(p, 'device-mgmt-serial')
  await inPeri('GPIO').click()
  await p.waitForTimeout(900)
  await h.shot(p, 'device-mgmt-gpio')
  await inPeri('USB').click()
  await p.waitForTimeout(700)
  await h.shot(p, 'device-mgmt-usb')
  await inPeri('I2C').click()
  await p.waitForTimeout(700)
  await h.shot(p, 'device-mgmt-i2c')
  const i2cCard = p.locator('.sysop-card', { hasText: 'I2C' }).first()
  h.check('I2C 卡片已加载', await i2cCard.isVisible())
  await i2cCard.locator('button', { hasText: '刷新' }).click()
  await p.waitForTimeout(1200)
  h.check('I2C 刷新后无错误提示', !(await i2cCard.locator('.el-alert--error').count()))

  // 没接硬件的三类外设也要有配置界面
  await inPeri('4G').click()
  await p.waitForTimeout(500)
  await h.shot(p, 'device-mgmt-4g')
  const m4 = await p.locator('.sysop').innerText()
  h.check('4G 有 APN 拨号配置', m4.includes('APN') && m4.includes('拨号'), m4.slice(0, 300))
  await inPeri('Wi-Fi').click()
  await p.waitForTimeout(500)
  await h.shot(p, 'device-mgmt-wifi')
  const wifi = await p.locator('.sysop').innerText()
  h.check('Wi-Fi 有扫描与连接表单',
    wifi.includes('SSID') && wifi.includes('连接'), wifi.slice(0, 300))
  await inPeri('蓝牙').click()
  await p.waitForTimeout(500)
  await h.shot(p, 'device-mgmt-ble')
  const ble = await p.locator('.sysop').innerText()
  h.check('蓝牙有适配器与扫描开关',
    ble.includes('适配器') && ble.includes('扫描'), ble.slice(0, 300))

  // 名称/备注：元数据在父组件，外设分组只负责展示与触发编辑
  await inPeri('USB').click()
  await p.waitForTimeout(800)
  const usbEdit = p.locator('.el-table__row .sysop-edit').first()
  if (await usbEdit.count()) {
    await usbEdit.click()
    await p.waitForSelector('.el-dialog:visible', { timeout: 5000 })
    h.check('外设名称编辑弹窗由父组件打开',
      (await p.locator('.el-dialog:visible').innerText()).includes('名称与备注'))
    await p.locator('.el-dialog:visible button', { hasText: '取消' }).click()
    await p.waitForTimeout(300)
  }

  // 设备分组：身份 / 时间 / 电源 / Agent 能力
  await p.locator('.sysop-cats > .el-tabs__header .el-tabs__item', { hasText: '设备' }).first().click()
  await p.waitForSelector('.devpanel', { timeout: 15000 })
  await p.waitForTimeout(2000)
  const dp = (await p.locator('.devpanel').innerText()).replace(/\n/g, ' | ')
  h.check('设备管理显示主机名与系统', dp.includes('主机名') && dp.includes('内核'), dp.slice(0, 300))
  h.check('设备管理显示设备时间', dp.includes('设备时间'), dp.slice(0, 300))
  h.check('设备管理显示时区与 RTC', dp.includes('时区') && dp.includes('RTC'), dp.slice(0, 300))
  h.check('设备管理显示电源操作', dp.includes('重启') && dp.includes('关机'), dp.slice(0, 400))
  h.check('设备管理显示 Agent 能力', dp.includes('Agent 能力') && dp.includes('提权'), dp.slice(0, 400))

  // 主机名输入框带出当前值，保存按钮在无权限时才禁用（harness 是超管）
  const nameInput = p.locator('.devpanel input').first()
  h.check('主机名已回填', (await nameInput.inputValue()).length > 0, await nameInput.inputValue())
  h.check('主机名保存按钮可用', !(await p.locator('.devpanel button', { hasText: '保存' }).first().isDisabled()))

  // 电源按钮在 agent 未开对应能力时置灰而不是隐藏
  const powerBtns = p.locator('.dp-power button')
  h.check('电源区有两个按钮', (await powerBtns.count()) === 2, await powerBtns.count())

  await h.shot(p, 'device-mgmt')

  // 390px：设备分组与外设分组都不能出现页面级横向滚动
  await p.setViewportSize({ width: 390, height: 844 })
  await p.waitForTimeout(600)
  const noOverflowDev = await p.evaluate(() =>
    document.documentElement.scrollWidth <= window.innerWidth + 1)
  h.check('手机：设备分组无横向溢出', noOverflowDev,
    await p.evaluate(() => [document.documentElement.scrollWidth, window.innerWidth]))
  await h.shot(p, 'device-mgmt-mobile-device')
  await p.locator('.sysop-cats > .el-tabs__header .el-tabs__item', { hasText: '外设' }).first().click()
  await p.waitForTimeout(500)
  await p.locator('.peri-tabs .el-tabs__item', { hasText: 'Wi-Fi' }).first().click()
  await p.waitForTimeout(900)
  const noOverflowPeri = await p.evaluate(() =>
    document.documentElement.scrollWidth <= window.innerWidth + 1)
  h.check('手机：外设分组无横向溢出', noOverflowPeri,
    await p.evaluate(() => [document.documentElement.scrollWidth, window.innerWidth]))
  await h.shot(p, 'device-mgmt-mobile-peri')

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

// 插件交互（IxD）：键盘选行与动作菜单、动作回执与重试、日志暂停。
// 不真的改系统状态：确认框一律取消，回滚用「没有待回滚配置」制造一次可控失败。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const open = async (id) => {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=' + id,
      { waitUntil: 'domcontentloaded' })
    await p.waitForSelector('.plg-card', { timeout: 30000 })
    await p.waitForTimeout(1500)
  }

  // ---- 1. 键盘：↑↓ 选行、Shift+F10 菜单、Esc 关闭、Enter 主操作
  await open('sysop-svc')
  const wrap = p.locator('.plg-table-wrap.plg-kb').first()
  h.check('有动作的表格可键盘聚焦', (await wrap.count()) > 0, '')
  if (await wrap.count()) {
    await wrap.focus()
    await p.keyboard.press('ArrowDown')
    await p.waitForTimeout(300)
    h.check('方向键选中一行', (await p.locator('.plg-kb-on').count()) === 1, '')

    await p.keyboard.press('Shift+F10')
    await p.waitForSelector('.plg-kb-item', { timeout: 5000 })
    const menu = (await p.locator('.plg-kb-item').allInnerTexts()).map((x) => x.trim())
    h.check('Shift+F10 打开动作菜单', menu.length > 0, menu.join(','))
    await p.keyboard.press('Escape')
    await p.waitForTimeout(300)
    h.check('Esc 关闭动作菜单', (await p.locator('.plg-kb-item:visible').count()) === 0, '')

    await wrap.focus()
    await p.keyboard.press('Enter')
    await p.waitForSelector('.el-message-box', { timeout: 8000 })
    h.check('Enter 执行选中行的主操作', /启动|停止|重启|启用|禁用/.test(await p.locator('.el-message-box').innerText()), '')
    await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
    await p.waitForTimeout(400)
    h.check('取消确认后焦点回到表格', await wrap.evaluate((el) => el === document.activeElement), '')
    await h.shot(p, 'ixd-keyboard')
  }

  // ---- 2. 回执：抽屉表单提交失败要留在卡片里并可重试
  // 测试环境没有 root 辅助服务，静态地址应用会失败，正好验证失败回执与重试。
  await open('sysop-net')
  await p.locator('.plg-cats .el-segmented__item', { hasText: '配置与回滚' }).first().click()
  await p.waitForTimeout(1000)
  const netCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '静态地址' }) }).first()
  await netCard.locator('.plg-drawer-entry button').first().click()
  await p.waitForSelector('.plg-form-drawer:visible', { timeout: 8000 })
  const drawer = p.locator('.plg-form-drawer:visible')
  await drawer.locator('.el-select').first().click()
  await p.waitForSelector('.el-select-dropdown:visible', { timeout: 8000 })
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item').first().click()
  await p.waitForTimeout(250)
  await drawer.locator('.el-form-item').filter({ hasText: '地址/前缀' }).locator('input').fill('192.168.99.99/24')
  await drawer.locator('button', { hasText: '应用' }).click()
  await p.waitForSelector('.el-message-box', { timeout: 8000 })
  await p.locator('.el-message-box__btns button', { hasText: '确定' }).click()
  await p.waitForSelector('.plg-receipt.is-err', { timeout: 20000 })
  const receipt = (await p.locator('.plg-receipt.is-err').innerText()).replace(/\s+/g, ' ')
  h.check('失败回执说明动作与原因', /失败：/.test(receipt) &&
    /root 辅助|root 权限|辅助服务/.test(receipt), receipt)
  h.check('失败回执提供重试', (await p.locator('.plg-receipt.is-err button', { hasText: '重试' }).count()) > 0, '')
  await h.shot(p, 'ixd-receipt')
  await p.locator('.plg-receipt.is-err button', { hasText: '重试' }).click()
  await p.waitForSelector('.el-message-box', { timeout: 8000 })
  h.check('重试危险动作会重新确认', /(网络|继续|回滚)/.test(await p.locator('.el-message-box').innerText()), '')
  await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
  await p.waitForTimeout(300)

  // ---- 3. 日志暂停：控制台日志提供暂停/继续跟随（无输出时也可暂停订阅）
  await open('sysop-svc')
  const logCard = p.locator('.plg-card').filter({ hasText: '服务日志' }).first()
  await p.waitForTimeout(1800)
  const pause = logCard.locator('button', { hasText: '暂停跟随' }).first()
  h.check('日志提供暂停跟随', (await pause.count()) > 0, '')
  if (await pause.count()) {
    await pause.click()
    await p.waitForTimeout(400)
    h.check('暂停后显示已暂停', /已暂停/.test(await logCard.innerText()), '')
    await h.shot(p, 'ixd-log-paused')
    await logCard.locator('button', { hasText: '继续跟随' }).click()
    await p.waitForTimeout(500)
    h.check('继续后恢复跟随', !/已暂停/.test(await logCard.innerText()), '')
  }

  h.check('交互用例无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})().catch((e) => {
  console.error(e)
  process.exit(1)
})

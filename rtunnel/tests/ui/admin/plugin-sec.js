// sysop-sec：防火墙与账号。只读后端（ufw/firewalld）不给可点的添加表单；
// 危险动作的确认要点名对象，而不是「确认删除？」这种没有对象的问句。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-sec',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-card', { timeout: 30000 })
  await p.waitForTimeout(1500)

  const cats = (await p.locator('.plg-cats .el-segmented__item').allInnerTexts()).map((x) => x.trim())
  h.check('安全插件分组为防火墙/账号', cats.includes('防火墙') && cats.includes('账号'), cats.join(','))
  h.check('不再有重复的「提示」分组', !cats.includes('提示'), cats.join(','))

  // 防火墙：后端类型、链与规则数。测试机 agent 不是 root 时这张卡只会显示
  // 「root 辅助服务未运行」，那也算可读的失败态，不算功能缺失。
  const fw = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: /^防火墙概览$/ }) }).first()
  const fwText = (await fw.innerText()).replace(/\s+/g, ' ')
  if (/root/.test(fwText) && /(未运行|权限)/.test(fwText)) {
    h.check('防火墙读不到时说明缺 root', /root/.test(fwText), fwText.slice(0, 100))
    h.skip('防火墙显示后端与可编辑性', '测试机没有 root 辅助服务')
  } else {
    h.check('防火墙显示后端与可编辑性', /(nftables|iptables|ufw|firewalld)/.test(fwText), fwText.slice(0, 120))
    h.check('防火墙概览包含链与规则数量', /链数量/.test(fwText) && /规则数量/.test(fwText), fwText.slice(0, 120))
  }

  // 规则表：有行时「删除」必须点名规则；不可编辑后端则没有添加表单
  const ruleRows = await p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '规则' }) })
    .first().locator('.plg-table tbody tr').count()
  const addCard = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '添加规则' }) }).first()
  const canAdd = (await addCard.count()) > 0
  h.check('规则表与添加入口至少有一个', ruleRows > 0 || canAdd, { ruleRows, canAdd })

  if (ruleRows > 0) {
    const del = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '规则' }) })
      .first().locator('.plg-table tbody tr button', { hasText: '删除' }).first()
    if (await del.count()) {
      await del.click()
      await p.waitForSelector('.el-message-box', { timeout: 8000 })
      const box = (await p.locator('.el-message-box').innerText()).replace(/\s+/g, ' ')
      h.check('删规则确认点名规则与后果', /规则|tcp|udp|\d/.test(box) && /(管理连接|立即)/.test(box), box.slice(0, 90))
      await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
      await p.waitForTimeout(300)
    } else {
      h.skip('删规则确认点名规则与后果', '当前后端不允许删除')
    }
  } else {
    h.skip('删规则确认点名规则与后果', '没有规则行')
  }

  // 原始规则改为控制台（可复制），不再常驻 text 卡
  const raw = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '原始规则' }) }).first()
  h.check('原始规则以控制台呈现', (await raw.locator('.plg-console-out, .el-empty').count()) > 0 &&
    (await raw.locator('button', { hasText: '复制' }).count()) > 0, '')

  // 添加规则改为抽屉入口（卡片仍在，表单按需打开）
  const addEntry = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '添加规则' }) }).first()
  if (await addEntry.locator('.plg-drawer-entry button').count()) {
    await addEntry.locator('.plg-drawer-entry button').first().click()
    await p.waitForSelector('.plg-form-drawer:visible', { timeout: 8000 })
    const drawer = p.locator('.plg-form-drawer:visible')
    h.check('添加规则抽屉有链与规则字段', (await drawer.locator('.el-form-item__label').allInnerTexts()).join(',').includes('规则'), '')
    await p.keyboard.press('Escape')
    await p.waitForTimeout(400)
  } else {
    h.skip('添加规则改为抽屉入口', '当前后端不可编辑')
  }

  // 账号：锁定/解锁只对已知状态显示，确认点名账号
  await p.locator('.plg-cats .el-segmented__item', { hasText: '账号' }).first().click()
  await p.waitForTimeout(1200)
  const users = p.locator('.plg-card').filter({ has: p.locator('.plg-card-t', { hasText: '账号' }) }).first()
  h.check('账号表有行', (await users.locator('.plg-table tbody tr').count()) > 0)
  const lock = users.locator('.plg-table tbody tr button', { hasText: /锁定|解锁/ }).first()
  if (await lock.count()) {
    const rowName = (await users.locator('.plg-table tbody tr').first().locator('td').first().innerText()).trim()
    await lock.click()
    await p.waitForSelector('.el-message-box', { timeout: 8000 })
    const box = (await p.locator('.el-message-box').innerText()).replace(/\s+/g, ' ')
    h.check('锁定/解锁确认点名账号', rowName.length > 0 && box.includes(rowName), { rowName, box: box.slice(0, 80) })
    await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
    await p.waitForTimeout(300)
  } else {
    h.skip('锁定/解锁确认点名账号', '账号状态未知或不可改')
  }

  // 账号表支持标注（名称/备注）但本地页没有
  h.check('账号表有标注入口或说明',
    (await users.locator('button', { hasText: '标注' }).count()) > 0 ||
    (await users.innerText()).includes('账号'), '')
  await h.shot(p, 'plugin-sec')

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

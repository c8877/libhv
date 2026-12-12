// 网络快照的分段切换：一张表在 TCP/UDP/UNIX 间换数据源，IPC 同理
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const openNet = async () => {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-net',
      { waitUntil: 'domcontentloaded' })
    await p.waitForSelector('.plg-cards > .plg-card', { timeout: 30000 })
    await p.waitForTimeout(2400)
  }

  await openNet()
  h.check('网络快照只剩三张卡', (await p.locator('.plg-cards > .plg-card').count()) === 3,
    await p.locator('.plg-card-t').allInnerTexts())

  const conn = p.locator('.plg-card').filter({ has: p.locator('.el-segmented') }).first()
  h.check('连接卡有分段控件', (await conn.locator('.el-segmented__item').count()) === 3, '')
  const tcpHeads = (await conn.locator('.plg-table th').allInnerTexts()).map((x) => x.trim())
  h.check('默认 TCP（有本地地址、无 inode）', tcpHeads.includes('本地地址') && !tcpHeads.includes('inode'), tcpHeads)
  await h.shot(p, 'net-tcp')

  await conn.locator('.el-segmented__item', { hasText: 'UDP' }).first().click()
  await p.waitForTimeout(1600)
  const udpHeads = (await conn.locator('.plg-table th').allInnerTexts()).map((x) => x.trim())
  h.check('UDP 有远端地址列', udpHeads.includes('远端地址') && !udpHeads.includes('inode'), udpHeads)
  await h.shot(p, 'net-udp')

  await conn.locator('.el-segmented__item', { hasText: 'UNIX' }).first().click()
  await p.waitForTimeout(1600)
  const unixHeads = (await conn.locator('.plg-table th').allInnerTexts()).map((x) => x.trim())
  h.check('UNIX 有路径与 inode 列', unixHeads.includes('路径') && unixHeads.includes('inode'), unixHeads)

  // IPC 卡：四类共用一张表
  // 「连接统计」kv 里也有 IPC 字样，用分段控件 + 卡片标题定位
  const ipc = p.locator('.plg-card').filter({ has: p.locator('.el-segmented') }).nth(1)
  h.check('IPC 卡有四段', (await ipc.locator('.el-segmented__item').count()) === 4, '')
  await ipc.locator('.el-segmented__item', { hasText: 'MSG' }).first().click()
  await p.waitForTimeout(1400)
  const ipcHeads = (await ipc.locator('.plg-table th').allInnerTexts()).map((x) => x.trim())
  h.check('MSG 有消息数列', ipcHeads.includes('消息数') || ipcHeads.includes('已用'), ipcHeads)
  await h.shot(p, 'net-ipc-msg')

  h.check('无 JS 报错', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  const go = async (id) => {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=' + id, { waitUntil: 'domcontentloaded' })
    await p.waitForTimeout(2500)
  }
  const scrollBottom = async () => {
    await p.evaluate(() => {
      const el = document.querySelector('.page') || document.scrollingElement
      el.scrollTop = el.scrollHeight
    })
    await p.waitForTimeout(600)
  }

  await go('sysinfo-storage')
  await scrollBottom()
  const tree = p.locator('.plg-card').filter({ hasText: '开始扫描' }).first()
  console.log('TREE-TEXT:', (await tree.innerText().catch(() => '')).replace(/\s+/g, ' ').slice(0, 240))
  await h.shot(p, 'tree-bottom')

  await go('sysinfo-proc')
  const procHeads = await p.locator('.plg-card .plg-table th').allInnerTexts()
  console.log('PROC-HEADS:', procHeads.map(s => s.trim()).filter(Boolean).join(' | '))
  const procCard = p.locator('.plg-card .plg-table').first()
  const box = await procCard.boundingBox()
  console.log('PROC-TABLE-BOX', box && Math.round(box.width) + 'x' + Math.round(box.height))
  await h.shot(p, 'proc-top')
  await scrollBottom()
  await h.shot(p, 'proc-bottom')

  await go('sysop-net')
  await scrollBottom()
  await h.shot(p, 'net-bottom')

  console.log('ERRS', errs.length, errs.slice(0, 4))
  await b.close()
  h.finish()
})().catch(e => { console.error('THROW', e.message); process.exit(1) })

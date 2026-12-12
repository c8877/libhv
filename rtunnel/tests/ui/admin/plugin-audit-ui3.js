const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p } = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await h.login(p)
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-svc', { waitUntil: 'domcontentloaded' })
  await p.waitForTimeout(3000)
  const out = await p.evaluate(() => {
    const card = document.querySelector('.plg-card')
    const cw = card.clientWidth
    const rows = []
    card.querySelectorAll('*').forEach((el) => {
      const r = el.getBoundingClientRect()
      const cr = card.getBoundingClientRect()
      if (r.right > cr.right + 1 && !el.closest('.el-table')) {
        rows.push({
          tag: el.tagName.toLowerCase(),
          cls: String(el.className).slice(0, 50),
          right: Math.round(r.right),
          w: Math.round(r.width),
        })
      }
    })
    return { cw, sw: card.scrollWidth, cardRight: Math.round(card.getBoundingClientRect().right), rows: rows.slice(0, 12) }
  })
  console.log('OVERFLOW-PARTS', JSON.stringify(out))
  await p.screenshot({ path: `${h.ART}/m-svc.png`, fullPage: true })
  await b.close()
  h.finish()
})().catch(e => { console.error('THROW', e.message); process.exit(1) })

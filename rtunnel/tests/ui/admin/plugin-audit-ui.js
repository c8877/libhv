const h = require('../lib/harness')

const PLUGINS = (process.env.AUDIT_PLUGINS || 'sysop-host,sysop-proc,sysop-svc,sysop-sec,sysop-net,sysop-dev,sysinfo-proc,sysinfo-net,sysinfo-storage').split(',')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  for (const id of PLUGINS) {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=' + id, { waitUntil: 'domcontentloaded' })
    await p.waitForTimeout(3000)
    const groups = await p.locator('.plg-tabs .el-tabs__item').allInnerTexts()
    const cards = await p.locator('.plg-card').count()
    const info = await p.$$eval('.plg-card', els => els.map((e, i) => {
      const r = e.getBoundingClientRect()
      const head = e.querySelector('.plg-card-head')
      return {
        i, w: Math.round(r.width), h: Math.round(r.height),
        title: (head ? head.innerText : '').replace(/\s+/g, ' ').slice(0, 40),
        sw: e.scrollWidth, cw: e.clientWidth,
        empty: !!e.querySelector('.el-empty'), skel: !!e.querySelector('.el-skeleton'),
        rows: e.querySelectorAll('.plg-table tbody tr').length,
        btns: e.querySelectorAll('button').length,
      }
    }))
    console.log('\n== ' + id + '  groups=' + groups.length + ' [' + groups.join('|') + '] cards=' + cards)
    for (const x of info) {
      const flags = []
      if (x.sw > x.cw + 4) flags.push('OVERFLOW ' + x.sw + '>' + x.cw)
      if (x.empty) flags.push('EMPTY')
      if (x.skel) flags.push('SKEL')
      if (x.h < 90) flags.push('SHORT')
      console.log(`  [${x.i}] ${x.w}x${x.h} "${x.title}" rows=${x.rows} btns=${x.btns} ${flags.join(' ')}`)
    }
    await p.screenshot({ path: `${h.ART}/audit-${id}-0.png`, fullPage: true })
    for (let i = 1; i < groups.length; i++) {
      await p.locator('.plg-tabs .el-tabs__item').nth(i).click()
      await p.waitForTimeout(2200)
      const er = await p.locator('.plg-card .el-empty').count()
      const rw = await p.locator('.plg-card .plg-table tbody tr').count()
      console.log(`  -- group ${groups[i]}: emptyCards=${er} rows=${rw}`)
      await p.screenshot({ path: `${h.ART}/audit-${id}-${i}.png`, fullPage: true })
    }
  }
  await p.setViewportSize({ width: 390, height: 844 })
  for (const id of ['sysop-svc', 'sysop-dev']) {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=' + id, { waitUntil: 'domcontentloaded' })
    await p.waitForTimeout(2500)
    const ov = await p.$$eval('.plg-card', els => els.map((e, i) => ({ i, sw: e.scrollWidth, cw: e.clientWidth })).filter(x => x.sw > x.cw + 4))
    console.log('\nMOBILE ' + id + ' overflow=' + (ov.length ? JSON.stringify(ov) : '-'))
    await p.screenshot({ path: `${h.ART}/audit-mobile-${id}.png`, fullPage: true })
  }
  console.log('\nERRS', errs.length, errs.slice(0, 5))
  await b.close()
  h.finish()
})().catch(e => { console.error('THROW', e.message); process.exit(1) })

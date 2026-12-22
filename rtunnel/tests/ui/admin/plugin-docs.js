// 插件中心开发指南 / 开发文档页签：仓库 docs/plugin-guide.md 与 docs/plugin-dev.md 直接渲染，
// 目录与章节一致、可跳转、代码块有语言与复制按钮、可互相切换、账号页可创建「插件开发者」角色。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  // ---- 开发指南 ----
  await p.goto(h.A + '/#/plugins?view=develop&sub=guide')
  await p.waitForSelector('.plugin-doc .md-body', { timeout: 25000 })
  await p.waitForTimeout(600)

  const guideH2 = await p.locator('.plugin-doc .md-body h2').count()
  h.check('开发指南章节数量', guideH2 >= 8, 'h2=' + guideH2)
  const guideToc = await p.locator('.plugin-doc .toc-item').count()
  h.check('开发指南目录与章节一致', guideToc === guideH2, guideToc + ' vs ' + guideH2)
  const guideText = await p.locator('.plugin-doc .md-body').innerText()
  for (const k of ['先看全流程', '开发者账号与发布令牌', '创建第一个插件', '构建与本地自检', '发布、审核与公开', '安装、调用与验证', '常见问题与排查']) {
    h.check('指南包含: ' + k, guideText.includes(k))
  }
  const strong = await p.locator('.plugin-doc .md-body strong').count()
  h.check('指南强调被渲染', strong > 0 && !guideText.includes('**'), 'strong=' + strong)
  const codes = await p.locator('.plugin-doc .md-code').count()
  const copies = await p.locator('.plugin-doc .md-code .md-copy').count()
  h.check('指南代码块带复制按钮', codes >= 3 && copies === codes, 'codes=' + codes + ' copies=' + copies)
  h.check('指南表格已渲染', (await p.locator('.plugin-doc .md-table table tr').count()) >= 4)

  // 目录跳转
  await p.locator('.plugin-doc .toc-item', { hasText: '常见问题与排查' }).click()
  await p.waitForTimeout(2000)
  const inView = await p.evaluate(() => {
    const el = document.querySelector('.plugin-doc h2[id^="troubleshoot"], #troubleshoot')
    if (!el) return false
    const r = el.getBoundingClientRect()
    return r.top < window.innerHeight && r.bottom > 0
  })
  h.check('指南目录可跳转到章节', inView)

  // ---- 切换到开发文档 ----
  await p.locator('.plg-tabs .el-tabs__item', { hasText: '开发文档' }).click()
  await p.waitForTimeout(700)
  h.check('切换后路由到开发文档', p.url().includes('view=develop') && p.url().includes('sub=dev'), p.url())
  await p.waitForSelector('.plugin-doc .md-body', { timeout: 15000 })
  await p.waitForTimeout(400)
  const devH2 = await p.locator('.plugin-doc .md-body h2').count()
  h.check('开发文档章节数量', devH2 >= 8, 'h2=' + devH2)
  const devToc = await p.locator('.plugin-doc .toc-item').count()
  h.check('开发文档目录与章节一致', devToc === devH2, devToc + ' vs ' + devH2)
  const devText = await p.locator('.plugin-doc .md-body').innerText()
  for (const k of ['框架与边界', 'ABI 3', 'plugin.json v2', '界面 schema', '发布状态机与权限', '平台接口速查']) {
    h.check('文档包含: ' + k, devText.includes(k))
  }
  // 切回开发指南
  await p.locator('.plg-tabs .el-tabs__item', { hasText: '开发指南' }).click()
  await p.waitForTimeout(600)
  h.check('可切回开发指南', p.url().includes('view=develop') && p.url().includes('sub=guide'), p.url())
  h.check('接口文档入口存在', (await p.locator('.plugin-doc .doc-bar button', { hasText: '接口文档' }).count()) === 1)

  // ---- 账号页角色下拉包含插件开发者 ----
  await p.goto(h.A + '/#/accounts')
  await p.waitForSelector('.el-table', { timeout: 15000 })
  await p.locator('button', { hasText: '新建账号' }).click()
  const dlg = p.locator('.el-dialog:visible')
  await dlg.waitFor({ timeout: 8000 })
  await dlg.locator('.el-select').click()
  await p.waitForTimeout(400)
  const optsText = await p.locator('.el-select-dropdown__item:visible').allInnerTexts()
  h.check('账号角色可选插件开发者', optsText.some((t) => t.includes('插件开发者')), optsText)

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

// 插件中心页：仓库表与部署任务的桌面/手机布局。
// 手机端必须把版本/大小/时间折进插件单元格、操作收进「更多」下拉，
// 否则 390px 下要横向滚动才能看到操作列。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')

const SO = path.resolve(__dirname, '../../../../build/plugins/sysop-host/libsysop-host.so')
const VER = '9.9.8'

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const api = (m, pth, data) => p.request[m](h.A + pth, data === undefined ? {} : { data })
  const repoOf = async () => ((await (await api('get', '/api/v1/plugins')).json()) || {}).items || []

  // 本地测试 relay 的仓库默认是空的：先入库两个版本，行级与抽屉断言才有对象。
  // 没有构建产物就跳过（与 plugin-platform 同一口径）。
  const created = []
  const ensureVersion = async (v) => {
    if (!fs.existsSync(SO)) return false
    const dir = 'plugins/_incoming/uicenter' + v.replace(/\./g, '')
    await api('post', '/api/v1/plugins/upload/libsysop-host.so?dir=' + encodeURIComponent(dir),
      fs.readFileSync(SO))
    const c = await (await api('post', '/api/v1/plugins/commit', {
      id: 'sysop-host', version: v, arch: 'x86_64', dir, name: 'libsysop-host.so',
      label: '主机与系统（测试）', description: '插件中心布局用例', changelog: 'ui ' + v,
      doc: '# 主机与系统\n\n| op | 权限 |\n|---|---|\n| `host` | 读 |\n',
    })).json()
    if (c.ok === true) created.push(v)
    return c.ok === true
  }

  const repo0 = await repoOf()
  const host0 = repo0.find((x) => x.id === 'sysop-host')
  if (!host0) {
    if (!fs.existsSync(SO)) {
      h.skip('插件中心布局用例', '仓库里没有 sysop-host 且没有构建产物 ' + SO)
      await b.close()
      return h.finish()
    }
    await ensureVersion('9.9.8')
    await ensureVersion('9.9.7')
  } else if (host0.versions.length < 2) {
    await ensureVersion('9.9.7')
  }

  const openCenter = async (which) => {
    await p.goto(h.A + '/#/plugins', { waitUntil: 'domcontentloaded' })
    await p.waitForSelector('.plg-table:visible', { timeout: 25000 })
    await p.waitForTimeout(1500)
    if (which === 'jobs') {
      await p.locator('.plg-tabs .el-tabs__item', { hasText: '部署任务' }).click()
      // 同一 URL 的 goto 只改 hash、不会重新挂载页面：任务列表是进页面时取的，
      // 这里显式点一次「刷新」，否则刚创建的任务不会出现在表里（真实用户也这么做）
      await p.locator('.panel-head button', { hasText: '刷新' }).click()
      await p.waitForTimeout(1500)
    }
  }

  // ---------------- 桌面 ----------------
  await openCenter('repo')
  // 两个页签的表格同时存在于 DOM（非活动页 display:none），必须只看可见的那张
  const heads = (await p.locator('.plg-table:visible th').allInnerTexts()).map((x) => x.trim())
  h.check('桌面仓库表列齐全', ['插件', '版本', '大小', '更新时间', '说明', '操作'].every((x) => heads.includes(x)), heads)
  const repoRows = await p.locator('.plg-table:visible tbody tr').count()
  h.check('仓库列出插件', repoRows > 0, repoRows)
  const firstRow = p.locator('.plg-table:visible tbody tr').first()
  // 版本不再是行内下拉（改下拉会静默改变整行的大小/时间/操作目标）
  h.check('桌面行内没有版本下拉', (await firstRow.locator('.el-select').count()) === 0, '')
  const verCell = (await firstRow.locator('td').nth(1).innerText()).replace(/\s+/g, ' ')
  h.check('版本列显示最新版与版本数', /\d+\.\d+\.\d+/.test(verCell) && /共 \d+ 个版本/.test(verCell), verCell)
  const deskBtns = (await firstRow.locator('button').allInnerTexts()).map((x) => x.trim())
  h.check('桌面行内是说明/下载/部署…',
    deskBtns.includes('说明') && deskBtns.includes('下载') && deskBtns.some((x) => x.includes('部署')), deskBtns)
  const deskBox = await p.$eval('.plg-table', (e) => ({ sw: e.scrollWidth, cw: e.clientWidth }))
  h.check('桌面表格不横向溢出', deskBox.sw <= deskBox.cw + 2, deskBox)
  await h.shot(p, 'center-desktop')

  // ---------------- 手机：仓库 ----------------
  await p.setViewportSize({ width: 390, height: 844 })
  await openCenter('repo')
  const docW = await p.evaluate(() => ({ doc: document.documentElement.scrollWidth, win: window.innerWidth }))
  h.check('手机端页面不横向滚动', docW.doc <= docW.win + 1, docW)

  const mHeads = (await p.locator('.plg-table:visible th').allInnerTexts()).map((x) => x.trim())
  h.check('手机端仓库表只留插件与操作', mHeads.includes('插件') && !mHeads.includes('更新时间') &&
    !mHeads.includes('大小') && !mHeads.includes('说明'), mHeads)

  const mRow = p.locator('.plg-table:visible tbody tr').first()
  const cellTxt = (await mRow.locator('td').first().innerText()).replace(/\s+/g, ' ')
  h.check('手机端插件格含版本与大小', /\d+\.\d+\.\d+/.test(cellTxt) && /(KiB|MiB| B)/.test(cellTxt), cellTxt.slice(0, 80))
  h.check('手机端不再用版本下拉', (await mRow.locator('.el-select').count()) === 0, '')
  h.check('手机端操作收进「更多」', (await mRow.locator('button', { hasText: '更多' }).count()) === 1, '')

  h.check('手机端有版本数入口',
    (await mRow.locator('button', { hasText: '个版本' }).count()) === 1, '')

  // 先截图再开菜单：Esc 关菜单有动画，截在动画里会拍到半开的浮层
  await h.shot(p, 'center-repo-mobile')
  await mRow.locator('button', { hasText: '更多' }).click()
  await p.waitForSelector('.el-dropdown-menu:visible', { timeout: 5000 })
  const menu = (await p.locator('.el-dropdown-menu:visible').innerText()).replace(/\s+/g, ' ')
  h.check('手机端下拉含说明/部署/版本', /说明/.test(menu) && /部署/.test(menu) && /个版本/.test(menu), menu)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(400)

  // 版本抽屉：行内「共 N 个版本」打开，逐版本给说明/下载/部署…/删除
  await mRow.locator('button', { hasText: '个版本' }).click()
  await p.waitForSelector('.el-drawer:visible .ver-table', { timeout: 8000 })
  await p.waitForTimeout(500)
  const verRows = await p.locator('.el-drawer:visible .ver-table tbody tr').count()
  h.check('版本抽屉列出全部版本', verRows >= 1, verRows)
  const verHead = await p.locator('.el-drawer:visible .ver-head').innerText()
  h.check('抽屉头写清版本数与构建数', /个版本/.test(verHead) && /个构建/.test(verHead),
    verHead.replace(/\s+/g, ' '))
  const verText = await p.locator('.el-drawer:visible .ver-table').innerText()
  h.check('版本抽屉标出最新版', /最新/.test(verText), verText.replace(/\s+/g, ' ').slice(0, 80))
  await h.shot(p, 'center-vers-mobile')
  await p.locator('.el-drawer:visible .ver-table tbody tr').first().locator('button', { hasText: '操作' }).click()
  await p.waitForSelector('.el-dropdown-menu:visible', { timeout: 5000 })
  const verMenu = (await p.locator('.el-dropdown-menu:visible').innerText()).replace(/\s+/g, ' ')
  h.check('版本抽屉有删除入口', /删除版本/.test(verMenu), verMenu)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(300)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(400)

  // ---------------- 手机：部署任务 ----------------
  // 没有任务就先造一条（reload 不需要版本，成功失败都只用于验证行内容）
  const jobs0 = ((await (await api('get', '/api/v1/plugins/jobs')).json()) || {}).items || []
  if (!jobs0.length) {
    await api('post', '/api/v1/plugins/deploy', { action: 'reload', id: 'sysop-host', devids: [h.DEV] })
    await p.waitForTimeout(1500)
  }
  await openCenter('jobs')
  const jHeads = (await p.locator('.plg-table:visible th').allInnerTexts()).map((x) => x.trim())
  h.check('手机端任务表合并设备与插件', jHeads.includes('设备 / 插件') && !jHeads.includes('动作') &&
    !jHeads.includes('插件') && !jHeads.includes('时间'), jHeads)
  const jFirst = p.locator('.plg-table:visible tbody tr').first()
  if (await jFirst.count()) {
    const jTxt = (await jFirst.innerText()).replace(/\s+/g, ' ')
    h.check('手机端任务行含插件名与动作', /sys[a-z]+-/.test(jTxt) &&
      /(安装\/更新|加载|设置|停止|卸载|重载|删除|回滚|切换)/.test(jTxt), jTxt.slice(0, 100))
    h.check('手机端任务操作也是下拉', (await jFirst.locator('button', { hasText: '更多' }).count()) === 1, '')
  } else {
    h.skip('手机端任务行内容', '没有部署任务')
  }
  const jDoc = await p.evaluate(() => ({ doc: document.documentElement.scrollWidth, win: window.innerWidth }))
  h.check('手机端任务页不横向滚动', jDoc.doc <= jDoc.win + 1, jDoc)
  await h.shot(p, 'center-jobs-mobile')

  // ---------------- 手机：上传弹窗不超出屏幕 ----------------
  await openCenter('repo')
  await p.locator('button', { hasText: '上传插件' }).click()
  await p.waitForTimeout(700)
  const dlg = await p.locator('.el-dialog').boundingBox()
  h.check('上传弹窗不超出手机屏幕', dlg && dlg.width <= 390 && dlg.x >= 0, dlg)
  await h.shot(p, 'center-upload-mobile')
  await p.locator('.el-dialog button', { hasText: '取消' }).click()
  await p.waitForTimeout(400)

  h.check('插件中心无 JS 错误', errs.length === 0, errs.slice(0, 3))

  // 清理：只删本用例入库的测试版本
  for (const v of created) {
    await api('delete', '/api/v1/plugins/sysop-host?version=' + v + '&arch=x86_64')
  }
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

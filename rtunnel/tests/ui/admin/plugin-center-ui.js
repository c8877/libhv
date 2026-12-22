// 插件中心页：市场子页签、仓库表与部署任务的桌面/手机布局。
// 手机端折叠次要列、操作收进「更多」下拉，否则 390px 下要横向滚动才能看到操作列。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')
const { commitBody } = require('../lib/plugin-v2')

const SO = process.env.PLUGIN_SO || [
  path.resolve(__dirname, '../../../../build/rtunnel-x86_64-release-dynamic/plugins/agent/sysop-host/libsysop-host.so'),
  path.resolve(__dirname, '../../../../build/plugins/sysop-host/libsysop-host.so'),
].find((x) => fs.existsSync(x)) || ''

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const api = (m, pth, data) => p.request[m](h.A + pth, data === undefined ? {} : { data })
  const repoOf = async () => ((await (await api('get', '/api/v1/plugins?page_size=100')).json()) || {}).items || []

  // 本地测试 relay 的仓库默认是空的：先入库两个版本，行级与详情断言才有对象。
  const created = []
  const ensureVersion = async (v) => {
    if (!fs.existsSync(SO)) return false
    const dir = 'plugins/_incoming/agent/uicenter' + v.replace(/\./g, '')
    await api('post', '/api/v1/plugins/upload/libsysop-host.so?dir=' + encodeURIComponent(dir),
      fs.readFileSync(SO))
    const c = await (await api('post', '/api/v1/plugins/commit', commitBody({
      kind: 'agent', id: 'sysop-host', version: v, arch: 'x86_64', dir,
      name: '主机与系统（测试）', description: '插件中心布局用例', changelog: 'ui ' + v,
      type: 'ops', category: 'system', tags: ['系统', '主机'], keywords: ['host', 'sysop'],
      license: 'MIT',
      doc: '# 主机与系统\n\n## 功能\n插件中心布局用例\n\n## 操作\n| op | 权限 |\n|---|---|\n| `host` | 读 |\n',
    }))).json()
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
    // SemVer 必须先小后大入库
    await ensureVersion('9.9.7')
    await ensureVersion('9.9.8')
  } else if ((host0.versions || []).length < 2) {
    const top = (host0.versions || []).map((v) => v.version).sort().pop() || '0.0.0'
    const v = '9.9.' + (Number(top.split('.')[2]) + 1 || 9)
    await ensureVersion(v)
  }

  const openCenter = async (which) => {
    const sub = which === 'jobs' ? 'jobs' : 'repo'
    await p.goto(h.A + '/#/plugins?view=market&tab=agent&sub=' + sub, { waitUntil: 'domcontentloaded' })
    if (which === 'jobs') {
      await p.waitForSelector('.plg-jobs-bar', { timeout: 25000 })
      await p.locator('.panel-head button', { hasText: '刷新' }).click()
      await p.waitForTimeout(1200)
    } else {
      await p.waitForSelector('.plg-table:visible tbody tr', { timeout: 25000 })
      await p.waitForTimeout(800)
    }
  }

  // ---------------- 桌面 ----------------
  await openCenter('repo')
  const heads = (await p.locator('.plg-table:visible th').allInnerTexts()).map((x) => x.trim())
  h.check('桌面仓库表列齐全',
    ['插件', '类型/分类', '开发者', '评分', '下载 / 安装', '版本', '更新时间', '操作'].every((x) => heads.includes(x)), heads)
  const kindTabs = (await p.locator('.plg-kind-tabs > .el-tabs__header .el-tabs__item').allInnerTexts()).map((x) => x.trim())
  h.check('插件中心按类型分页签', ['Agent 插件', 'Relay 插件', 'Client 插件'].every((x) => kindTabs.includes(x)), kindTabs)
  await p.locator('.plg-kind-tabs > .el-tabs__header .el-tabs__item', { hasText: 'Relay 插件' }).click()
  await p.waitForTimeout(900)
  h.check('Relay 页签记住在 URL', new URL(p.url()).hash.includes('tab=relay'), p.url())
  if (await p.locator('.plg-table:visible').count()) {
    const relayHeads = (await p.locator('.plg-table:visible').innerText()).replace(/\s+/g, ' ')
    h.check('Relay 插件页有当前 relay 列', /当前 relay/.test(relayHeads), relayHeads.slice(0, 160))
  } else {
    h.skip('Relay 插件页有当前 relay 列', '仓库里没有 relay 插件')
  }
  await p.locator('.plg-kind-tabs > .el-tabs__header .el-tabs__item', { hasText: 'Client 插件' }).click()
  await p.waitForTimeout(800)
  await p.locator('.plg-kind-tabs > .el-tabs__header .el-tabs__item', { hasText: 'Agent 插件' }).click()
  await p.waitForTimeout(800)
  await p.waitForSelector('.plg-table:visible tbody tr', { timeout: 20000 })
  const repoRows = await p.locator('.plg-table:visible tbody tr').count()
  h.check('仓库列出插件', repoRows > 0, repoRows)
  const firstRow = p.locator('.plg-table:visible tbody tr').first()
  h.check('桌面行内没有版本下拉', (await firstRow.locator('.el-select').count()) === 0, '')
  // 第 0 列是勾选框，第 1 列插件，第 2 列类型/分类
  const typeCell = (await firstRow.locator('td').nth(2).innerText()).replace(/\s+/g, ' ')
  h.check('类型/分类列有中文名', /运维管理|系统配置/.test(typeCell), typeCell)
  const deskBtns = (await firstRow.locator('button').allInnerTexts()).map((x) => x.trim())
  h.check('桌面行内是详情/部署…',
    deskBtns.includes('详情') && deskBtns.some((x) => x.includes('部署')), deskBtns)
  const deskBox = await p.$eval('.plg-table', (e) => ({ sw: e.scrollWidth, cw: e.clientWidth }))
  h.check('桌面表格不横向溢出', deskBox.sw <= deskBox.cw + 2, deskBox)
  await h.shot(p, 'center-desktop')

  // ---------------- 手机：仓库 ----------------
  await p.setViewportSize({ width: 390, height: 844 })
  await openCenter('repo')
  const docW = await p.evaluate(() => ({ doc: document.documentElement.scrollWidth, win: window.innerWidth }))
  h.check('手机端页面不横向滚动', docW.doc <= docW.win + 1, docW)

  const mHeads = (await p.locator('.plg-table:visible th').allInnerTexts()).map((x) => x.trim()).filter(Boolean)
  h.check('手机端仓库表只留插件列', mHeads.length === 1 && mHeads[0] === '插件', mHeads)

  const mRow = p.locator('.plg-table:visible tbody tr').first()
  const cellTxt = (await mRow.locator('td').first().innerText()).replace(/\s+/g, ' ')
  h.check('手机端插件格含版本与开发者', /\d+\.\d+\.\d+/.test(cellTxt) && /官方|official/.test(cellTxt), cellTxt.slice(0, 100))
  h.check('手机端不再用版本下拉', (await mRow.locator('.el-select').count()) === 0, '')
  h.check('手机端操作收进「更多」', (await mRow.locator('button', { hasText: '更多' }).count()) === 1, '')

  await h.shot(p, 'center-repo-mobile')
  await mRow.locator('button', { hasText: '更多' }).click()
  await p.waitForSelector('.el-dropdown-menu:visible', { timeout: 5000 })
  const menu = (await p.locator('.el-dropdown-menu:visible').innerText()).replace(/\s+/g, ' ')
  h.check('手机端下拉含详情/部署/下载', /详情/.test(menu) && /部署/.test(menu) && /下载/.test(menu), menu)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(400)

  // 点插件名进详情：版本表、最新标记、页签齐全
  await mRow.locator('.plg-name a').first().click()
  await p.waitForSelector('.pd-tabs', { timeout: 20000 })
  await p.waitForTimeout(900)
  h.check('点插件名跳到详情页', new URL(p.url()).hash.includes('/plugins/agent/sysop-host'), p.url())
  const pdRows = await p.locator('.pd-table:visible tbody tr').count()
  h.check('详情页列出全部版本', pdRows >= 1, pdRows)
  const pdText = (await p.locator('.pd-table:visible').innerText()).replace(/\s+/g, ' ')
  h.check('详情页标出最新版', /最新/.test(pdText), pdText.slice(0, 80))
  const pdTabNames = await p.locator('.pd-tabs .el-tabs__item').allInnerTexts()
  h.check('详情页页签齐全',
    ['概览', '版本', '说明', '评分与评论', '相似推荐', '部署记录'].every((x) => pdTabNames.some((t) => t.includes(x))), pdTabNames)
  await h.shot(p, 'center-detail-mobile')

  // ---------------- 手机：部署任务 ----------------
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

  // ---------------- 桌面：搜索 / 批量部署 / 失败重试 ----------------
  await p.setViewportSize({ width: 1440, height: 1000 })
  await openCenter('repo')
  const before = await p.locator('.plg-table:visible tbody tr').count()
  await p.locator('.repo-q input:visible').fill('sysop')
  await p.locator('.repo-q input:visible').press('Enter')
  await p.waitForTimeout(800)
  h.check('搜索按名称/ID 过滤', (await p.locator('.plg-table:visible tbody tr').count()) === before, before)
  await p.locator('.repo-q input:visible').fill('zzz-nothing')
  await p.locator('.repo-q input:visible').press('Enter')
  await p.waitForTimeout(900)
  h.check('搜索无结果给空态', /没有匹配的插件/.test(await p.locator('.repo-pane').innerText()), '')
  await p.locator('.repo-q input:visible').fill('')
  await p.locator('.repo-q input:visible').press('Enter')
  await p.waitForTimeout(800)

  // 勾选 → 批量部署：对话框列出所选插件、动作里没有危险项
  await p.locator('.plg-table:visible tbody tr .el-checkbox').first().click()
  await p.waitForTimeout(300)
  h.check('勾选后出现批量入口', (await p.locator('.plg-repo-bar:visible button', { hasText: '批量部署' }).count()) === 1, '')
  await p.locator('.plg-repo-bar:visible button', { hasText: '批量部署' }).click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 8000 })
  await p.waitForTimeout(600)
  const bdText = (await p.locator('.el-dialog:visible').innerText()).replace(/\s+/g, ' ')
  h.check('批量对话框列出所选插件与设备', /批量部署/.test(bdText) && /台设备/.test(bdText), bdText.slice(0, 120))
  await p.locator('.el-dialog:visible .el-select').first().click()
  await p.waitForSelector('.el-select-dropdown:visible', { timeout: 5000 })
  const acts = (await p.locator('.el-select-dropdown:visible').innerText()).replace(/\s+/g, ' ')
  h.check('批量动作不含删除/移除', !/删除|移除/.test(acts), acts)
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: '安装 / 升级' }).first().click()
  await p.keyboard.press('Escape')
  await p.waitForTimeout(600)
  await p.locator('.el-dialog:visible .el-select').last().click()
  await p.waitForSelector('.el-select-dropdown:visible', { timeout: 5000 })
  await p.waitForTimeout(600)
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item').first().click({ timeout: 8000 })
  await p.waitForTimeout(400)
  const devOpts = p.locator('.el-select-dropdown:visible .el-select-dropdown__item')
  if (await devOpts.count() >= 2) await devOpts.nth(1).click({ timeout: 8000 })
  await p.locator('.el-dialog:visible .el-dialog__header').click({ position: { x: 10, y: 10 } })
  await p.waitForTimeout(500)
  await p.locator('.el-dialog:visible button', { hasText: '创建作业' }).click()
  await p.waitForTimeout(2500)
  await p.waitForSelector('.plg-jobs-bar', { timeout: 15000 }).catch(() => {})
  h.check('批量部署后跳到任务页', (await p.locator('.plg-jobs-bar').count()) >= 1, '')
  const jobText = (await p.locator('.plg-table:visible').innerText()).replace(/\s+/g, ' ')
  h.check('任务页出现批量作业', /sysop-host/.test(jobText), jobText.slice(0, 120))
  h.check('任务页按批次合并', (await p.locator('.plg-table:visible .batch-n').count()) >= 1, '')

  // 失败重试：造一条必然失败的任务（插件不存在），再重试
  await api('post', '/api/v1/plugins/deploy', { action: 'load', id: 'sysop-ghost', devids: [h.DEV] })
  await p.waitForTimeout(1500)
  await p.locator('.panel-head button', { hasText: '刷新' }).click()
  await p.waitForTimeout(1200)
  await p.locator('.plg-jobs-bar .el-segmented__item', { hasText: '失败' }).click()
  await p.waitForTimeout(900)
  const failText = (await p.locator('.plg-table:visible').innerText()).replace(/\s+/g, ' ')
  h.check('失败筛选只剩失败行', /sysop-ghost/.test(failText) && /失败/.test(failText), failText.slice(0, 120))
  h.check('错误列给人话而不是原始串', !/sha256 mismatch|ENOSPC/.test(failText), failText.slice(0, 120))
  h.check('失败行给重试入口',
    (await p.locator('.plg-table:visible tbody tr').first().locator('button', { hasText: '重试' }).count()) === 1, '')
  await p.locator('.plg-jobs-bar button', { hasText: '重试失败项' }).click()
  await p.waitForTimeout(2000)
  h.check('重试后给出结果提示', /已重试|重试失败/.test(await p.locator('.el-message').last().innerText()), '')

  h.check('插件中心无 JS 错误', errs.length === 0, errs.slice(0, 3))

  // 清理：仓库里的测试版本要删，设备上被装上去的也要切回随包版本再删。
  const listed = await (await api('post', '/api/v1/agents/' + h.DEV + '/plugin',
    { op: 'plugin_list', params: {} })).json()
  const host = ((listed.data && listed.data.items) || []).find((x) => x.id === 'sysop-host')
  const bundled = ((host && host.versions) || []).find((v) => v.builtin)?.version || ''
  for (const v of created) {
    if (bundled) {
      await api('post', '/api/v1/plugins/deploy',
        { action: 'activate', id: 'sysop-host', version: bundled, devids: [h.DEV] })
    }
    await api('post', '/api/v1/plugins/deploy',
      { action: 'delete_version', id: 'sysop-host', version: v, devids: [h.DEV] })
    await api('delete', '/api/v1/plugins/agent/sysop-host?version=' + v + '&arch=x86_64')
  }
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

// 插件详情页：版本 / 说明 / 部署记录三个页签，深链可分享，手机端合并列
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')
const { commitBody } = require('../lib/plugin-v2')

const SO = process.env.PLUGIN_SO || [
  path.resolve(__dirname, '../../../../build/rtunnel-x86_64-release-dynamic/plugins/agent/sysop-host/libsysop-host.so'),
  path.resolve(__dirname, '../../../../build/plugins/sysop-host/libsysop-host.so'),
].find((x) => fs.existsSync(x)) || ''
const ID = 'sysop-host'

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const api = (m, u, d) => p.request[m](h.A + u, d ? { data: d } : {})
  const created = []

  // 仓库里要有至少两个版本，才能验证「最新」与版本表
  const repo = await (await api('get', '/api/v1/plugins')).json()
  const host = ((repo && repo.items) || []).find((x) => x.id === ID)
  const ensure = async (v) => {
    if (!fs.existsSync(SO)) return false
    const dir = 'plugins/_incoming/agent/pd' + v.replace(/\./g, '')
    await api('post', '/api/v1/plugins/upload/libsysop-host.so?dir=' + encodeURIComponent(dir),
      fs.readFileSync(SO))
    const c = await (await api('post', '/api/v1/plugins/commit', commitBody({
      kind: 'agent', id: ID, version: v, arch: 'x86_64', dir, name: '主机与系统（测试）',
      description: '插件详情页用例', changelog: 'pd ' + v,
      publisher: 'official', type: 'ops', category: 'system',
      tags: ['系统', '主机'], keywords: ['detail', 'host'], license: 'MIT',
      doc: '# 主机与系统\n\n## 功能\n插件详情页用例\n\n## 操作\n| op | 权限 |\n|---|---|\n| `host` | 读 |\n\n```text\n┌────┐\n│ ok │\n└────┘\n```\n',
    }))).json()
    if (c.ok === true) created.push(v)
    return c.ok === true
  }
  if (!host) {
    if (!fs.existsSync(SO)) {
      h.skip('插件详情页', '仓库里没有 sysop-host 且没有构建产物')
      await b.close()
      return h.finish()
    }
    await ensure('8.8.7')
    await ensure('8.8.8')
  } else if (host.versions.length < 2) {
    const top = host.versions.map((v) => v.version).sort().pop() || '8.8.0'
    const parts = top.split('.').map((n) => parseInt(n, 10) || 0)
    await ensure(parts[0] + '.' + parts[1] + '.' + (parts[2] + 1))
  }

  const openDetail = async (query = '') => {
    await p.goto(h.A + '/#/plugins/agent/' + ID + query, { waitUntil: 'domcontentloaded' })
    await p.waitForSelector('.pd-tabs', { timeout: 30000 })
    await p.waitForTimeout(1200)
  }

  // ---------------- 桌面 ----------------
  await openDetail()
  h.check('详情页标题是插件名', (await p.locator('.panel-head h2').innerText()).trim().length > 0,
    await p.locator('.panel-head h2').innerText())
  h.check('详情页显示插件 ID', (await p.locator('.pd-id').innerText()).trim() === ID, '')
  const meta = (await p.locator('.pd-meta').innerText()).replace(/\s+/g, ' ')
  h.check('meta 显示最新版与版本/构建数', /最新 \d+\.\d+\.\d+/.test(meta) && /个版本/.test(meta) && /个构建/.test(meta), meta)

  const verHeads = (await p.locator('.pd-table:visible th').allInnerTexts()).map((x) => x.trim())
  h.check('版本表列齐全', ['版本', '架构', '大小', '更新时间', '变更记录', '操作'].every((x) => verHeads.includes(x)), verHeads)
  const verFirst = (await p.locator('.pd-table:visible tbody tr').first().innerText()).replace(/\s+/g, ' ')
  h.check('首行是最新版并带最新标记', /最新/.test(verFirst), verFirst.slice(0, 80))

  // 版本表按架构筛选（仓库里只有一个架构时整行隐藏）
  const archSel = p.locator('.pd-ver-bar .el-select')
  if (await archSel.count()) {
    const before = await p.locator('.pd-table:visible tbody tr').count()
    await archSel.click()
    await p.waitForTimeout(300)
    await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: 'armv7l' }).first().click()
    await p.waitForTimeout(500)
    const after = await p.locator('.pd-table:visible tbody tr').count()
    h.check('按架构筛选版本行', after <= before, `${before} -> ${after}`)
    await archSel.click()
    await p.waitForTimeout(300)
    await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: '全部架构' }).first().click()
    await p.waitForTimeout(400)
  } else {
    h.skip('按架构筛选版本行', '仓库里只有一个架构')
  }

  // 设备版本对比：仓库有最新版，设备上的版本要么已是最新要么可升级
  await p.locator('.pd-ver-bar button', { hasText: '对比设备版本' }).click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 10000 })
  await p.waitForTimeout(2000)
  const cmpTxt = (await p.locator('.el-dialog:visible').innerText()).replace(/\s+/g, ' ')
  const cmpRows = await p.locator('.el-dialog:visible tbody tr').count()
  h.check('对比表列出设备与状态', cmpRows > 0 && /(已是最新|可升级|未安装|离线|读取失败)/.test(cmpTxt), cmpTxt.slice(0, 120))
  const cmpDeploy = p.locator('.el-dialog:visible tbody tr').first().locator('button', { hasText: '部署…' })
  if (await cmpDeploy.isEnabled().catch(() => false)) {
    await cmpDeploy.click()
    await p.waitForTimeout(900)
    const dlg2 = p.locator('.el-dialog:visible').last()
    const btn = dlg2.locator('button', { hasText: '创建作业' })
    h.check('从对比表部署预选该设备', /（1 台）/.test(await btn.innerText()), await btn.innerText())
    await dlg2.locator('button', { hasText: '取消' }).click()
    await p.waitForTimeout(400)
  } else {
    h.skip('从对比表部署预选该设备', '设备离线')
  }
  await p.locator('.el-dialog:visible .el-dialog__headerbtn').first().click()
  await p.waitForTimeout(500)
  await h.shot(p, 'pd-desktop')

  // 说明页签：Markdown（含表格与 ASCII 图）
  await p.locator('.pd-tabs .el-tabs__item', { hasText: '说明' }).click()
  await p.waitForTimeout(900)
  const docText = (await p.locator('.pd-doc-bar').innerText()).replace(/\s+/g, ' ')
  h.check('说明页签有版本选择', /仅列出入库时带/.test(docText), docText)
  await p.waitForTimeout(400)
  h.check('说明正文渲染 Markdown', (await p.locator('.md-body, .markdown-body').count()) >= 1,
    await p.locator('.pd-tabs .el-tab-pane:visible').innerText().then((t) => t.slice(0, 80)).catch(() => ''))

  // 部署记录页签
  await p.locator('.pd-tabs .el-tabs__item', { hasText: '部署记录' }).click()
  await p.waitForTimeout(1000)
  const jobHeads = (await p.locator('.pd-table:visible th').allInnerTexts()).map((x) => x.trim())
  h.check('部署记录列齐全', jobHeads.includes('设备') && jobHeads.includes('状态'), jobHeads)

  // 部署对话框：版本可切、设备可选、创建作业
  // 先建一个只含这台设备的权限组，用「按分组」一键填入
  let gid = 0
  const devs = await (await api('get', '/api/v1/agents')).json()
  const devid = (Array.isArray(devs) && devs[0] && devs[0].devid) || ''
  if (devid) {
    const g = await (await api('post', '/api/v1/permission/groups', {
      name: 'UI 部署组', resources: [], devices: [devid], ports: '*',
    })).json()
    if (g && g.ok !== false && g.id) gid = g.id
    else if (g && g.data && g.data.id) gid = g.data.id
  }
  await p.locator('.panel-head button', { hasText: '部署…' }).click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 8000 })
  await p.waitForTimeout(500)
  const dlg = (await p.locator('.el-dialog:visible').innerText()).replace(/\s+/g, ' ')
  h.check('部署对话框带插件与版本', /部署到设备/.test(dlg) && /\d+\.\d+\.\d+/.test(dlg), dlg.slice(0, 100))
  h.check('部署对话框动作是中文', /安装 \/ 升级/.test(dlg), dlg.slice(0, 120))
  if (gid) {
    const groupItem = p.locator('.el-dialog:visible .el-form-item').filter({ hasText: '按分组' })
    h.check('部署对话框有按分组入口', (await groupItem.count()) === 1, await groupItem.count())
    await groupItem.locator('.el-select').click()
    await p.waitForSelector('.el-select-dropdown:visible', { timeout: 5000 })
    await p.waitForTimeout(300)
    await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: 'UI 部署组' }).first().click()
    await p.waitForTimeout(800)
    const devItem = p.locator('.el-dialog:visible .el-form-item')
      .filter({ has: p.locator('.el-form-item__label', { hasText: /^设备$/ }) })
    const picked = (await devItem.innerText()).replace(/\s+/g, ' ')
    h.check('按分组填入组内设备', picked.includes(devid), picked.slice(0, 80))
  } else {
    h.skip('部署对话框按分组填设备', '当前环境没有设备或建组失败')
  }
  await p.locator('.el-dialog:visible .el-dialog__header').click({ position: { x: 10, y: 10 } })
  await p.waitForTimeout(400)
  h.check('选设备后可创建作业',
    !(await p.locator('.el-dialog:visible button', { hasText: '创建作业' }).isDisabled()), '')
  await h.shot(p, 'pd-deploy')
  await p.locator('.el-dialog:visible button', { hasText: '取消' }).click()
  await p.waitForTimeout(500)

  // 返回按钮回到仓库，且是同一浏览上下文
  await p.locator('.panel-head button', { hasText: '返回' }).click()
  await p.waitForTimeout(900)
  h.check('返回回到插件中心', /^#\/plugins(\?|$)/.test(new URL(p.url()).hash), p.url())

  // ---------------- 手机 ----------------
  await p.setViewportSize({ width: 390, height: 844 })
  await openDetail()
  const mHeads = (await p.locator('.pd-table:visible th').allInnerTexts()).map((x) => x.trim())
  h.check('手机端版本表只留版本与操作', !mHeads.includes('架构') && !mHeads.includes('变更记录'), mHeads)
  const mCell = (await p.locator('.pd-table:visible tbody tr').first().innerText()).replace(/\s+/g, ' ')
  h.check('手机端版本格含架构/大小/时间', /x86_64/.test(mCell) && /(KiB|MiB| B)/.test(mCell), mCell.slice(0, 80))
  const over = await p.evaluate(() => ({ d: document.documentElement.scrollWidth, w: window.innerWidth }))
  h.check('手机端页面不横向滚动', over.d <= over.w + 2, over)
  await h.shot(p, 'pd-mobile')

  h.check('详情页无 JS 错误', errs.length === 0, errs.slice(0, 3))

  // 清理本用例入库的版本
  if (gid) await api('delete', '/api/v1/permission/groups/' + gid)
  for (const v of created) {
    await api('delete', '/api/v1/plugins/agent/' + ID + '?version=' + v + '&arch=x86_64')
  }
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

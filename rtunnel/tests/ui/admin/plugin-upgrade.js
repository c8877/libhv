// 设备详情页的插件升级：仓库有新版本时，不展开管理区也能看到入口，
// 点「升级」确认后走 relay 部署任务，设备版本随之更新。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')
const { commitBody } = require('../lib/plugin-v2')

const SO = process.env.PLUGIN_SO || [
  path.resolve(__dirname, '../../../../build/rtunnel-x86_64-release-dynamic/plugins/agent/sysop-host/libsysop-host.so'),
  path.resolve(__dirname, '../../../../build/plugins/sysop-host/libsysop-host.so'),
].find((x) => fs.existsSync(x)) || ''
const VER = '9.9.8'

;(async () => {
  if (!fs.existsSync(SO)) {
    h.skip('插件升级用例', '没有构建产物 ' + SO)
    return h.finish()
  }
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  const api = (m, pth, data) => p.request[m](h.A + pth, data === undefined ? {} : { data })

  const dir = 'plugins/_incoming/agent/upgtest' + Date.now()
  await api('post', '/api/v1/plugins/upload/libsysop-host.so?dir=' + encodeURIComponent(dir),
    fs.readFileSync(SO))
  const commit = await (await api('post', '/api/v1/plugins/commit', commitBody({
    kind: 'agent', id: 'sysop-host', version: VER, arch: 'x86_64', dir, name: '主机与系统',
    description: 'uitest', changelog: '修复回环地址识别，新增温度传感器',
    publisher: 'official', type: 'ops', category: 'system',
    tags: ['系统', '主机'], keywords: ['upgrade'], license: 'MIT',
    doc: '# 主机与系统\n\n## 功能\n插件升级用例\n\n## 操作\n- host\n',
  }))).json()
  h.check('准备仓库版本', commit.ok === true, commit)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-update-bar', { timeout: 20000 })
  await p.waitForTimeout(500)
  const bar = (await p.locator('.plg-update-bar').innerText()).replace(/\s+/g, ' ')
  h.check('收起管理区也能看到可更新入口', bar.includes('可更新') && bar.includes('全部升级'), bar)
  await h.shot(p, 'plugin-update-bar')

  // 展开管理区，点行内升级
  await p.locator('.plg-manage .el-collapse-item__header').first().click()
  await p.waitForSelector('.plg-manage .plg-table tbody tr', { timeout: 20000 })
  const row = p.locator('.plg-manage .plg-table tbody tr', { hasText: 'sysop-host' }).first()
  const btn = row.locator('button', { hasText: '可更新' }).first()
  await btn.waitFor({ timeout: 15000 })
  await btn.click()
  await p.waitForSelector('.upg-head', { timeout: 10000 })
  // 等入场动画结束再截图，否则拍到的是 opacity:0 的第一帧
  await p.waitForTimeout(600)
  const dlg = (await p.locator('.el-dialog').innerText()).replace(/\s+/g, ' ')
  h.check('确认框写清版本变化', dlg.includes(VER), dlg.slice(0, 160))
  h.check('确认框带更新说明', dlg.includes('修复回环地址识别'), dlg.slice(0, 200))
  h.check('确认框写清目标设备', dlg.includes(h.DEV), dlg.slice(0, 200))
  await h.shot(p, 'plugin-upgrade-dialog')

  await p.locator('.el-dialog__footer button', { hasText: '立即升级' }).click()
  // 确认后这一行的仓库列变成进度条；等弹窗退场动画结束再截图
  await p.locator('.el-dialog').waitFor({ state: 'hidden', timeout: 5000 }).catch(() => {})
  const cellBar = row.locator('.plg-bar').first()
  await cellBar.waitFor({ timeout: 8000 }).catch(() => {})
  const phase = (await cellBar.innerText().catch(() => '')).replace(/\s+/g, ' ')
  h.check('确认后行内显示升级阶段', /排队中|推送中|安装中/.test(phase), phase)
  const now = await (await api('get', '/api/v1/plugins/jobs')).json()
  const jobNow = ((now && now.items) || []).find((x) => x.plugin === 'sysop-host' && x.version === VER)
  h.check('任务返回推送百分比字段', !!jobNow && typeof jobNow.pct === 'number', jobNow)
  await row.evaluate((el) => el.scrollIntoView({ block: 'center' }))
  await h.shot(p, 'plugin-upgrade-running')
  // 同一个进度条在深色主题下也要能读：填充和文字都用主题变量
  await p.evaluate(() => document.documentElement.classList.add('dark'))
  await p.waitForTimeout(300)
  await h.shot(p, 'plugin-upgrade-dark')
  await p.evaluate(() => document.documentElement.classList.remove('dark'))

  let vers = null
  for (let i = 0; i < 60; i++) {
    vers = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/plugin', {
      data: { op: 'plugin_versions', params: { id: 'sysop-host' } },
    })).json()
    if (vers.ok === true && (vers.data.items || []).some((v) => v.version === VER)) break
    await p.waitForTimeout(500)
  }
  h.check('设备上已切到新版本', vers.ok === true && (vers.data.items || []).some((v) => v.version === VER), vers)

  await p.waitForFunction(() => !document.querySelector('.plg-update-bar'), null, { timeout: 20000 })
    .catch(() => {})
  h.check('升级后可更新入口消失', (await p.locator('.plg-update-bar').count()) === 0, '')
  await p.waitForTimeout(600)
  await h.shot(p, 'plugin-upgrade-done')

  h.check('插件升级无 JS 错误', errs.length === 0, errs.slice(0, 3))

  // 清理：切回随包版本并删掉测试版本
  const listed = await (await api('post', '/api/v1/agents/' + h.DEV + '/plugin', { op: 'plugin_list', params: {} })).json()
  const host = ((listed.data && listed.data.items) || []).find((x) => x.id === 'sysop-host')
  const bundled = ((host && host.versions) || []).find((v) => v.builtin)?.version || '1.1.0'
  await api('post', '/api/v1/plugins/deploy', {
    action: 'activate', id: 'sysop-host', version: bundled, devids: [h.DEV],
  })
  await p.waitForTimeout(1500)
  await api('post', '/api/v1/plugins/deploy', {
    action: 'delete_version', id: 'sysop-host', version: VER, devids: [h.DEV],
  })
  await api('delete', '/api/v1/plugins/agent/sysop-host?version=' + VER + '&arch=x86_64')
  await b.close()
  h.finish()
})()

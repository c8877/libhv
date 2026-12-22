// 插件平台：仓库上传/入库/文档、批量部署（安装、加载、删除版本）与页面渲染。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')
const { commitBody } = require('../lib/plugin-v2')

const SO = process.env.PLUGIN_SO || [
  path.resolve(__dirname, '../../../../build/rtunnel-x86_64-release-dynamic/plugins/agent/sysop-host/libsysop-host.so'),
  path.resolve(__dirname, '../../../../build/plugins/sysop-host/libsysop-host.so'),
].find((x) => fs.existsSync(x)) || ''
const VER = '9.9.9'

;(async () => {
  if (!fs.existsSync(SO)) {
    h.skip('插件平台用例', '没有构建产物 ' + SO)
    return h.finish()
  }
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  const api = (m, pth, data) => p.request[m](h.A + pth, data === undefined ? {} : { data })
  const poll = async (batch) => {
    for (let i = 0; i < 60; i++) {
      const r = await (await api('get', '/api/v1/plugins/jobs?batch=' + encodeURIComponent(batch))).json()
      const items = (r && r.items) || []
      if (items.length && items.every((it) => ['success', 'failed', 'timeout', 'canceled'].includes(it.status))) return items
      await p.waitForTimeout(500)
    }
    return []
  }

  // ---- 上传 → 入库 -------------------------------------------------------
  const dir = 'plugins/_incoming/agent/uitest' + Date.now()
  const up = await api('post',
    '/api/v1/plugins/upload/libsysop-host.so?dir=' + encodeURIComponent(dir),
    fs.readFileSync(SO))
  h.check('上传插件包', up.status() === 200, up.status())

  const commit = await (await api('post', '/api/v1/plugins/commit', commitBody({
    kind: 'agent', id: 'sysop-host', version: VER, arch: 'x86_64', dir, name: '主机与系统（测试）',
    description: 'uitest', changelog: '测试版本',
    publisher: 'official', type: 'ops', category: 'system',
    tags: ['系统', '主机'], keywords: ['platform', 'host'], license: 'MIT',
    doc: '# 主机与系统\n\n## 功能\n插件平台用例\n\n## 操作\n| op | 权限 |\n|---|---|\n| `host` | 读 |\n',
  }))).json()
  h.check('入库到版本目录', commit.ok === true && commit.data && commit.data.version === VER, commit)

  const repo = await (await api('get', '/api/v1/plugins')).json()
  const item = ((repo && repo.items) || []).find((x) => x.id === 'sysop-host')
  h.check('仓库列出插件与版本', !!item && item.versions.some((v) => v.version === VER && v.arch === 'x86_64'), item)

  // 仓库有新版本、设备还没装：设备页插件管理表要红标提示（整行淡红）
  const openManage = async () => {
    await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins', { waitUntil: 'domcontentloaded' })
    // 插件列表异步回来后才渲染管理区，先等折叠头，避免在插件还没加载时点空
    await p.waitForSelector('.plg-manage .el-collapse-item__header', { timeout: 20000 })
    if (!(await p.locator('.plg-manage .el-collapse-item.is-active').count())) {
      await p.locator('.plg-manage .el-collapse-item__header').first().click()
    }
    await p.waitForSelector('.plg-manage .plg-table tbody tr', { timeout: 20000 })
    await p.waitForTimeout(500)
    return p.locator('.plg-manage .plg-table tbody tr', { hasText: 'sysop-host' }).first()
  }
  let hostRow = await openManage()
  await p.waitForSelector('.plg-manage .plg-table tbody tr', { timeout: 15000 }).catch(() => {})
  const upBtn = (await hostRow.locator('button', { hasText: '可更新' }).first().innerText().catch(() => ''))
    .replace(/\s+/g, ' ')
  h.check('仓库有新版本时行内给升级入口', /可更新/.test(upBtn) && upBtn.includes(VER), upBtn)
  h.check('有新版本的行整行高亮', ((await hostRow.getAttribute('class')) || '').includes('plg-row-update'),
    await hostRow.getAttribute('class'))
  // 管理区默认收起，可更新提示必须同时出现在收起区外面
  h.check('收起状态也能看到可更新入口',
    (await p.locator('.plg-update-bar').innerText().catch(() => '')).includes('可更新'),
    await p.locator('.plg-update-bar').innerText().catch(() => ''))

  const docTxt = await (await api('get', '/api/v1/plugins/agent/sysop-host/doc?version=' + VER + '&arch=x86_64')).text()
  h.check('返回 Markdown 说明', /主机与系统/.test(docTxt) && /\| op \|/.test(docTxt), docTxt.slice(0, 60))

  const dl = await api('get', '/api/v1/plugins/agent/sysop-host/download?version=' + VER + '&arch=x86_64')
  h.check('下载插件包', dl.status() === 200 && (await dl.body()).length > 1000, dl.status())

  // ---- 批量安装 → 设备上出现新版本 ---------------------------------------
  const dep = await (await api('post', '/api/v1/plugins/deploy', {
    action: 'install', id: 'sysop-host', version: VER, arch: 'x86_64', devids: [h.DEV],
  })).json()
  h.check('创建安装任务', dep.ok === true && dep.data.created === 1, dep)

  let jobs = await poll(dep.data.batch_id)
  h.check('安装任务成功', jobs.length === 1 && jobs[0].status === 'success', jobs)

  const vers = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/plugin', {
    data: { op: 'plugin_versions', params: { id: 'sysop-host' } },
  })).json()
  h.check('设备上出现新版本', vers.ok === true && (vers.data.items || []).some((v) => v.version === VER), vers)


  // ---- 切回随包版本，再删掉测试版本 ---------------------------------------
  // 随包版本号随发布会变，不能写死：列表只带版本数，完整版本表在 plugin_versions 里
  const bundledVer = ((vers.data && vers.data.items) || []).find((v) => v.builtin)?.version || ''
  h.check('能取到随包版本号', !!bundledVer, bundledVer)
  const back = await (await api('post', '/api/v1/plugins/deploy', {
    action: 'activate', id: 'sysop-host', version: bundledVer, arch: 'x86_64', devids: [h.DEV],
  })).json()
  jobs = await poll(back.data.batch_id)
  h.check('切换回随包版本', jobs.length === 1 && jobs[0].status === 'success', jobs)

  const del = await (await api('post', '/api/v1/plugins/deploy', {
    action: 'delete_version', id: 'sysop-host', version: VER, devids: [h.DEV],
  })).json()
  jobs = await poll(del.data.batch_id)
  h.check('删除测试版本', jobs.length === 1 && jobs[0].status === 'success', jobs)

  const vers2 = await (await p.request.post(h.A + '/api/v1/agents/' + h.DEV + '/plugin', {
    data: { op: 'plugin_versions', params: { id: 'sysop-host' } },
  })).json()
  h.check('测试版本已移除', vers2.ok === true && !(vers2.data.items || []).some((v) => v.version === VER), vers2)

  // ---- 页面 --------------------------------------------------------------
  await p.goto(h.A + '/#/plugins?view=market&tab=agent&sub=repo', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-table', { timeout: 20000 })
  await p.waitForTimeout(800)
  const body = await p.locator('.panel').innerText()
  h.check('插件中心列出仓库', /sysop-host/.test(body) && /主机与系统/.test(body), body.slice(0, 120))
  h.check('页面有上传入口', (await p.locator('button', { hasText: '上传插件' }).count()) > 0, '')
  await p.locator('.plg-views .el-tabs__item', { hasText: '发布与部署' }).click()
  await p.waitForSelector('.plg-tabs', { timeout: 8000 })
  await p.locator('.plg-tabs .el-tabs__item', { hasText: '部署任务' }).click()
  await p.waitForSelector('.plg-jobs-bar', { timeout: 8000 })
  h.check('发布与部署 → 部署任务可切换', (await p.locator('.plg-jobs-bar').count()) > 0, '')

  h.check('插件平台无 JS 错误', errs.length === 0, errs.slice(0, 3))

  // 清理仓库里的测试版本，红标也应随之消失（提示只跟仓库里实际存在的版本走）
  await api('delete', '/api/v1/plugins/agent/sysop-host?version=' + VER + '&arch=x86_64')
  hostRow = await openManage()
  await p.waitForFunction((ver) => ![...document.querySelectorAll('.plg-manage .plg-table button')]
    .some((x) => x.textContent.includes(ver)), VER, { timeout: 20000 }).catch(() => {})
  h.check('仓库删除后升级入口消失',
    (await hostRow.locator('button', { hasText: '可更新' }).count()) === 0,
    (await hostRow.innerText().catch(() => '')).replace(/\s+/g, ' ').slice(0, 90))
  await b.close()
  h.finish()
})()

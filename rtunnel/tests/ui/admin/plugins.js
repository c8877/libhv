// 插件页：列表/schema/调用、卸载后 sysop 不可用、重载恢复、页面动态渲染。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // 插件走独立入口（路由权限是 device.plugin.read），sysop 仍走 /sysop
  const sysop = (op, params) => p.request.post(
    h.A + '/api/v1/agents/' + h.DEV + (String(op).startsWith('plugin_') ? '/plugin' : '/sysop'),
    { data: { op, params: params || {} } })

  const list = await (await sysop('plugin_list')).json()
  const items = (list.data && list.data.items) || []
  const sp = items.find((x) => x.id === 'sysop')
  h.check('插件列表包含 sysop', !!sp, items.map((x) => x.id))
  h.check('sysop 已加载且随包', sp && sp.loaded === true && sp.builtin === true, sp && sp.error)
  h.check('声明 op 白名单', sp && sp.ops.some((x) => x.name === 'info') &&
    sp.ops.some((x) => x.name === 'user_lock' && x.write === true), sp && sp.ops.length)

  const schema = await (await sysop('plugin_schema', { id: 'sysop' })).json()
  const nav = (schema.data && schema.data.schema && schema.data.schema.nav) || []
  h.check('schema 带分组', nav.length >= 8 && nav.some((g) => g.id === 'users'), nav.map((g) => g.id))
  h.check('设备分组是数据卡片', nav.some((g) => g.id === 'host' && (g.cards || []).some((c) => c.type === 'kv')), '')

  const call = await (await sysop('plugin_call', { id: 'sysop', op: 'info' })).json()
  h.check('plugin_call 转发到 sysop', call.ok === true && call.data.agent_pid > 0, call.error || '')

  const readWrite = await (await sysop('plugin_call', { id: 'sysop', op: 'user_lock', params: { name: 'root', action: 'lock' } })).json()
  h.check('只读入口不能调写 op', readWrite.ok === false && /device\.plugin\.write/.test(readWrite.error || ''), readWrite)

  const undeclared = await (await sysop('plugin_call', { id: 'sysop', op: 'nope' })).json()
  h.check('未声明的 op 被拒', undeclared.ok === false && /未声明/.test(undeclared.error || ''), undeclared)

  // 卸载后 sysop 的旧入口也必须一起不可用，不能出现「插件卸了但功能还在」
  const un = await (await sysop('plugin_unload', { id: 'sysop' })).json()
  h.check('卸载 sysop', un.ok === true, un.error || '')
  const afterUnload = await (await sysop('info', {})).json()
  h.check('卸载后 sysop 调用给出明确原因', afterUnload.ok === false && /未加载/.test(afterUnload.error || ''),
    afterUnload)

  const back = await (await sysop('plugin_reload', { id: 'sysop' })).json()
  h.check('重载 sysop', back.ok === true, back.error || '')
  const afterReload = await (await sysop('info', {})).json()
  h.check('重载后 sysop 恢复', afterReload.ok === true, afterReload.error || '')

  const badInstall = await (await sysop('plugin_install', { path: '/tmp/not-exist.so' })).json()
  h.check('安装不存在的文件被拒', badInstall.ok === false && /不存在/.test(badInstall.error || ''), badInstall)

  // 页面：插件 tab 直接按 schema 渲染
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-view', { timeout: 30000 })
  await p.waitForTimeout(1500)
  const cards = await p.locator('.plg-card-t').allInnerTexts()
  h.check('设备分组渲染 kv 卡片', cards.includes('设备信息'), cards)
  h.check('kv 有主机名', (await p.locator('.plg-kv').first().innerText()).includes('主机名'), '')

  await p.locator('.plg-tabs .el-tabs__item', { hasText: '用户' }).click()
  await p.waitForTimeout(1200)
  const rows = await p.locator('.plg-table tbody tr').count()
  h.check('用户分组渲染表格', rows > 0, rows)

  const errText = await p.locator('.plg-view').innerText()
  h.check('插件页无错误提示', !/加载失败|插件不存在|未加载插件/.test(errText), errText.slice(0, 120))
  h.check('插件页无 JS 错误', errs.length === 0, errs.slice(0, 3))

  await b.close()
})()

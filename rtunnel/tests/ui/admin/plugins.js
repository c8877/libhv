// 插件页：列表/schema/调用、卸载后对应能力不可用、重载恢复、页面动态渲染。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // 系统运维已并入插件：所有 op 都走 /plugin，插件外的 op 用 plugin_call 包一层
  const at = h.A + '/api/v1/agents/' + h.DEV + '/plugin'
  const post = (body) => p.request.post(at, { data: body })
  const sysop = (op, params) => {
    const name = String(op)
    if (name.startsWith('plugin_')) return post({ op: name, params: params || {} })
    return post({ op: 'plugin_call', params: { id: 'sysop-host', op: name, params: params || {} } })
  }

  const list = await (await sysop('plugin_list')).json()
  const items = (list.data && list.data.items) || []
  const ids = items.map((x) => x.id)
  h.check('插件按功能拆分', ['sysop-host', 'sysop-proc', 'sysop-svc', 'sysop-sec', 'sysop-net', 'sysop-dev',
    'sysinfo-proc', 'sysinfo-net', 'sysinfo-storage', 'lan-scan', 'lan-nmap'].every((id) => ids.includes(id)), ids)
  const host = items.find((x) => x.id === 'sysop-host')
  // 按需加载：启动不 dlopen，但元数据（ops/schema/版本）必须齐，界面才能渲染
  h.check('sysop-host 随包且按需待命', host && host.builtin === true && host.enabled === true &&
    Array.isArray(host.ops) && host.ops.length > 0, host && host.error)
  h.check('声明 op 白名单', host && host.ops.some((x) => x.name === 'info') &&
    host.ops.some((x) => x.name === 'host_set' && x.write === true), host && host.ops.length)
  // 列表只带版本数（完整版本表按插件取，避免 11 个插件把 30KB 帧撑爆）
  h.check('列表带版本信息', host && host.version_count > 0 && (host.active_version || '').length > 0,
    host && [host.version_count, host.active_version])
  const vers = (await (await sysop('plugin_versions', { id: 'sysop-host' })).json())
  h.check('版本表按插件取', vers && vers.ok === true && (vers.data.items || []).length > 0,
    vers && (vers.data.items || []).length)
  h.check('随包插件带说明', host && host.has_doc === true, host && host.has_doc)

  const schema = await (await sysop('plugin_schema', { id: 'sysop-host' })).json()
  const nav = (schema.data && schema.data.schema && schema.data.schema.nav) || []
  h.check('schema 带分组', nav.length >= 1 && nav.some((g) => g.id === 'host'), nav.map((g) => g.id))
  h.check('主机分组首屏是键值描述', nav.some((g) => g.id === 'host' &&
    (g.cards || []).some((c) => c.id === 'host-stats' && c.type === 'kv')), '')

  // 进程/网络已经从核心搬到插件：接口输出仍是原来的形状
  const procs = await (await sysop('plugin_call', { id: 'sysinfo-proc', op: 'list',
    params: { page_size: 3, sort: 'cpu' } })).json()
  h.check('进程快照由插件提供', procs.ok === true && Array.isArray(procs.data.entries) &&
    procs.data.entries.length > 0 && procs.data.summary.total > 0, procs.error || '')
  const net = await (await sysop('plugin_call', { id: 'sysinfo-net', op: 'snapshot',
    params: { scope: 'tcp', page_size: 3 } })).json()
  h.check('网络快照由插件提供', net.ok === true && Array.isArray(net.data.tcp.entries) &&
    net.data.summary.tcp >= 0, net.error || '')
  const st = await (await sysop('plugin_call', { id: 'sysinfo-storage', op: 'mounts',
    params: {} })).json()
  h.check('挂载点容量由插件提供', st.ok === true && Array.isArray(st.data.rows) &&
    st.data.rows.length > 0, st.error || JSON.stringify(st.data || {}).slice(0, 120))
  const stTree = await (await sysop('plugin_call', { id: 'sysinfo-storage', op: 'tree',
    params: { mount: '/' } })).json()
  h.check('目录统计 op 已移除', stTree.ok !== true && /未声明/.test(stTree.error || ''),
    stTree.error || '')

  const procDoc = await (await sysop('plugin_doc', { id: 'sysinfo-proc' })).json()
  h.check('采集插件带 Markdown 说明', procDoc.ok === true && /操作/.test((procDoc.data || {}).doc || ''), '')

  const doc = await (await sysop('plugin_doc', { id: 'sysop-host' })).json()
  h.check('返回 Markdown 说明', doc.ok === true && /操作/.test((doc.data || {}).doc || ''), doc.error || '')

  const call = await (await sysop('plugin_call', { id: 'sysop-host', op: 'info' })).json()
  h.check('plugin_call 转发到宿主插件', call.ok === true && call.data.agent_pid > 0, call.error || '')

  const list2 = await (await sysop('plugin_list')).json()
  const host2 = ((list2.data && list2.data.items) || []).find((x) => x.id === 'sysop-host')
  h.check('首次调用后按需加载', host2 && host2.loaded === true && typeof host2.idle_ms === 'number',
    host2 && host2.error)

  const versions = await (await sysop('plugin_versions', { id: 'sysop-host' })).json()
  h.check('版本列表带当前版本', versions.ok === true &&
    (versions.data.items || []).some((v) => v.active === true), versions.error || '')

  const readWrite = await (await sysop('plugin_call', { id: 'sysop-sec', op: 'user_lock', params: { name: 'root', action: 'lock' } })).json()
  h.check('只读入口不能调写 op', readWrite.ok === false && /device\.plugin\.write/.test(readWrite.error || ''), readWrite)

  const undeclared = await (await sysop('plugin_call', { id: 'sysop-host', op: 'nope' })).json()
  h.check('未声明的 op 被拒', undeclared.ok === false && /未声明/.test(undeclared.error || ''), undeclared)

  // 卸载后该插件承载的运维能力必须一起不可用，不能出现「插件卸了但功能还在」
  const un = await (await sysop('plugin_unload', { id: 'sysop-host' })).json()
  h.check('卸载 sysop-host', un.ok === true, un.error || '')
  const afterUnload = await (await sysop('host', {})).json()
  h.check('卸载后 sysop 调用给出明确原因', afterUnload.ok === false && /sysop-host/.test(afterUnload.error || ''),
    afterUnload)

  const back = await (await sysop('plugin_reload', { id: 'sysop-host' })).json()
  h.check('重载 sysop-host', back.ok === true, back.error || '')
  const afterReload = await (await sysop('host', {})).json()
  h.check('重载后能力恢复', afterReload.ok === true, afterReload.error || '')

  const badInstall = await (await sysop('plugin_install', { path: '/tmp/not-exist.so' })).json()
  h.check('安装不存在的文件被拒', badInstall.ok === false && /不存在/.test(badInstall.error || ''), badInstall)

  // 页面：插件 tab 直接按 schema 渲染
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-view', { timeout: 30000 })
  await p.waitForTimeout(1500)
  const cards = await p.locator('.plg-card-t').allInnerTexts()
  h.check('主机分组渲染概览卡片', cards.includes('系统概览'), cards)
  h.check('概览描述有主机名', (await p.locator('.plg-card .el-descriptions').first().innerText()).includes('主机名'), '')

  // 一级页签平铺所有已安装插件，切换后各自都要有界面（不能只显示第一个）
  const plugTabs = p.locator('.plg-plugins .el-tabs__item')
  const plugNames = await plugTabs.allInnerTexts()
  const wantPlugins = [
    ['sysop-host', '系统'], ['sysop-proc', '诊断'], ['sysop-svc', '服务'], ['sysop-sec', '安全'],
    ['sysop-net', '网络'], ['sysop-dev', '外设'], ['sysinfo-proc', '进程'], ['sysinfo-net', '网络'],
    ['sysinfo-storage', '存储'],
  ]
  h.check('插件页平铺全部已安装插件', wantPlugins.every(([, n]) => plugNames.some((x) => x.includes(n))), plugNames)
  h.check('插件页签不带待命标记', !plugNames.some((x) => /待命/.test(x)), plugNames)
  h.check('打开的插件显示已加载', /已加载/.test(await p.locator('.plg-meta').innerText()),
    (await p.locator('.plg-meta').innerText()).slice(0, 80))
  const noUi = []
  for (const [id, name] of wantPlugins) {
    // 两个插件都叫「网络」，统一按插件 id 定位页签
    await p.locator('#tab-' + id).click()
    // 慢机器上 schema 请求可能超过 1s：等到卡片真的出来（或超时）再判断
    await p.waitForFunction((pid) => {
      const act = document.querySelector('#tab-' + pid)
      if (!act || !act.classList.contains('is-active')) return false
      return [...document.querySelectorAll('.plg-card-t')]
        .some((x) => x.textContent !== '插件管理' && x.textContent !== '版本')
    }, id, { timeout: 15000 }).catch(() => {})
    const titles = (await p.locator('.plg-card-t').allInnerTexts()).filter((x) => x !== '插件管理' && x !== '版本')
    if (!titles.length) noUi.push(name)
  }
  h.check('每个插件切换后都有界面', noUi.length === 0, noUi)
  h.check('切换插件写入 URL', (await p.evaluate(() => decodeURIComponent(location.hash))).includes('plugin='),
    await p.evaluate(() => decodeURIComponent(location.hash)))

  // 切插件时上一个插件的 schema 请求可能晚到：不能把旧插件界面留在新页签下
  await p.locator('#tab-sysop-host').click()
  await p.waitForTimeout(400)
  await p.route('**/api/v1/agents/*/plugin', async (route) => {
    let body = {}
    try { body = JSON.parse(route.request().postData() || '{}') } catch (e) {}
    if (body.op === 'plugin_schema' && (body.params || {}).id === 'sysop-sec') {
      await new Promise((r) => setTimeout(r, 1200))
    }
    await route.continue()
  })
  await p.locator('#tab-sysop-sec').click()
  await p.waitForTimeout(120)
  await p.locator('#tab-sysop-net').click()
  await p.waitForFunction(() => {
    const act = document.querySelector('#tab-sysop-net')
    if (!act || !act.classList.contains('is-active')) return false
    return [...document.querySelectorAll('.plg-card-t')].some((x) => x.textContent === '地址')
  }, null, { timeout: 15000 }).catch(() => {})
  await p.waitForTimeout(1500)
  const staleTitles = (await p.locator('.plg-card-t').allInnerTexts()).filter((x) => x !== '插件管理' && x !== '版本')
  await p.unroute('**/api/v1/agents/*/plugin')
  h.check('旧插件 schema 晚到不覆盖当前页签',
    staleTitles.includes('地址') && !staleTitles.includes('防火墙概览'), staleTitles)

  // 新开一次，点一下再后退，确认历史能回到默认插件
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 20000 })
  await p.waitForTimeout(1200)
  await p.locator('#tab-sysop-net').click()
  await p.waitForTimeout(1200)
  await p.goBack()
  await p.waitForTimeout(1200)
  h.check('后退回到默认插件', !(await p.evaluate(() => decodeURIComponent(location.hash))).includes('plugin=') &&
    (await p.locator('.plg-plugins .el-tabs__item.is-active').innerText()).includes('系统'),
    await p.evaluate(() => decodeURIComponent(location.hash)))

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysop-net',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-view', { timeout: 20000 })
  // 深链要等 schema 与卡片都到齐：慢机器上 1.5s 不够，而且卡片是异步拉的
  await p.waitForFunction(() => {
    const act = document.querySelector('#tab-sysop-net')
    if (!act || !act.classList.contains('is-active')) return false
    return [...document.querySelectorAll('.plg-card-t')].some((x) => x.textContent === '地址')
  }, null, { timeout: 30000 }).catch(() => {})
  const deepOk = (await p.locator('.plg-plugins .el-tabs__item.is-active').innerText()).includes('网络') &&
    (await p.locator('.plg-card-t').allInnerTexts()).includes('地址')
  h.check('插件深链恢复', deepOk, await p.evaluate(() => decodeURIComponent(location.hash)))

  // 后面按默认插件（主机与系统）验证卡片，先把页面停在默认状态
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 20000 })
  await p.waitForTimeout(1200)

  // 单分组主机页直接展示概览与资源限制表（不再有分组胶囊）
  await p.waitForTimeout(1200)
  const rows = await p.locator('.plg-table tbody tr').count()
  h.check('系统分组里的资源限制表有数据', rows > 0, rows)

  // 停用后界面仍然要能看到（静态 schema 与加载状态无关），只是不可操作
  await sysop('plugin_unload', { id: 'sysop-host' })
  await p.reload({ waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-view', { timeout: 20000 })
  await p.waitForTimeout(1500)
  h.check('停用时仍展示插件界面',
    (await p.locator('.plg-card-t').allInnerTexts()).includes('系统概览'), '')
  h.check('停用时给出只读提示',
    /已停用/.test(await p.locator('.plg-view').innerText()), '')
  await sysop('plugin_enable', { id: 'sysop-host' })
  await p.reload({ waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-view', { timeout: 20000 })
  await p.waitForTimeout(1500)

  const errText = await p.locator('.plg-view').innerText()
  h.check('插件页无错误提示', !/加载失败|插件不存在|未加载插件/.test(errText), errText.slice(0, 120))
  h.check('插件页无 JS 错误', errs.length === 0, errs.slice(0, 3))

  await b.close()
  h.finish()
})()

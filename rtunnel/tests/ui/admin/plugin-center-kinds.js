// 插件中心三类插件：Relay 插件安装到本 relay 并在详情页操作界面，
// Client 插件详情页给安装命令与 CLI 用法，仓库按 kind 隔离。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')
const { commitBody } = require('../lib/plugin-v2')

const RELAY_SO = process.env.RELAY_PLUGIN_SO || path.resolve(__dirname,
  '../../../../build_static/plugins/relay/relay-netprobe/librelay-netprobe.so')
const CLIENT_SO = process.env.CLIENT_PLUGIN_SO || path.resolve(__dirname,
  '../../../../build_static/plugins/client/client-netprobe/libclient-netprobe.so')
const pkgVersion = (so) => JSON.parse(fs.readFileSync(path.join(path.dirname(so), 'plugin.json'), 'utf8')).version
const RUNTIME = '/api/v1/relay-plugins'
const LOCAL = RUNTIME + '/relay-netprobe'
const LOCAL_PAGE = '/#/relay-plugins'

;(async () => {
  if (!fs.existsSync(RELAY_SO) || !fs.existsSync(CLIENT_SO)) {
    h.skip('插件中心分类用例', '缺少 relay/client netprobe 构建产物')
    return h.finish()
  }
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  const api = (m, pth, data) => p.request[m](h.A + pth, data === undefined ? {} : { data })
  const relayVer = pkgVersion(RELAY_SO)
  const clientVer = pkgVersion(CLIENT_SO)

  const commitPlugin = async (kind, id, so) => {
    const dir = 'plugins/_incoming/' + kind + '/uikind' + Date.now() + Math.random().toString(36).slice(2, 6)
    const up = await api('post', '/api/v1/plugins/upload/lib' + id + '.so?dir=' + encodeURIComponent(dir),
      fs.readFileSync(so))
    h.check(kind + ' 插件上传', up.status() === 200, up.status())
    const c = await (await api('post', '/api/v1/plugins/commit', commitBody({
      kind, id, version: pkgVersion(so), arch: 'x86_64', dir, name: kind + ' 探测（测试）',
      description: '插件中心分类用例', changelog: 'ui-kinds ' + Date.now(),
      publisher: 'official', type: 'network', category: 'tcp',
      tags: ['探测', '网络'], keywords: ['probe', 'tcp'], license: 'MIT',
      doc: '# ' + id + '\n\n## 功能\n插件中心分类用例文档\n\n## 操作\n- 探测\n',
    }))).json()
    h.check(kind + ' 插件入库', c.ok === true, c)
  }

  await commitPlugin('relay', 'relay-netprobe', RELAY_SO)
  await commitPlugin('client', 'client-netprobe', CLIENT_SO)

  // ---------------- Relay 插件：仓库 → 安装到本 relay → 详情界面 ----------------
  await p.goto(h.A + '/#/plugins?view=market&tab=relay&sub=repo', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-kind-seg', { timeout: 25000 })
  await p.waitForSelector('.plg-table:visible tbody tr', { timeout: 25000 })
  await p.waitForTimeout(800)
  const relayRow = p.locator('.plg-table:visible tbody tr', { hasText: 'relay-netprobe' }).first()
  h.check('Relay 页签列出仓库插件', (await relayRow.count()) === 1, '')
  const relayRowTxt = (await relayRow.innerText()).replace(/\s+/g, ' ')
  h.check('Relay 行显示本 relay 状态', /未安装/.test(relayRowTxt), relayRowTxt.slice(0, 120))

  await relayRow.locator('button', { hasText: '安装到本 relay' }).click()
  await p.waitForSelector('.el-message-box:visible', { timeout: 8000 })
  await p.locator('.el-message-box:visible button', { hasText: '确定' }).click()
  await p.waitForTimeout(1800)
  const relayRow2 = p.locator('.plg-table:visible tbody tr', { hasText: 'relay-netprobe' }).first()
  const relayRowTxt2 = (await relayRow2.innerText()).replace(/\s+/g, ' ')
  h.check('安装后本 relay 状态变为已加载', /已加载/.test(relayRowTxt2), relayRowTxt2.slice(0, 120))

  await relayRow2.locator('a').first().click()
  await p.waitForSelector('.pd-tabs', { timeout: 20000 })
  await p.waitForTimeout(600)
  h.check('Relay 详情页带类型标签',
    /Relay 插件/.test(await p.locator('.pd-kind').innerText()), await p.locator('.pd-kind').innerText())
  const relayTabs = (await p.locator('.pd-tabs .el-tabs__item').allInnerTexts()).map((x) => x.trim())
  h.check('Relay 详情页有本机状态与界面页签', relayTabs.includes('本机状态与界面'), relayTabs)
  await p.locator('.pd-tabs .el-tabs__item', { hasText: '本机状态与界面' }).click()
  await p.waitForTimeout(1500)
  const relayPane = (await p.locator('.pd-tabs .el-tab-pane:visible').innerText()).replace(/\s+/g, ' ')
  h.check('Relay 界面渲染插件 schema 卡片', /TCP 连通性/.test(relayPane), relayPane.slice(0, 160))
  await h.shot(p, 'plugin-center-relay-detail')

  // 通过界面卡片调用一次 tcp_connect：探测当前 relay 端口应可达
  const port = new URL(h.A).port
  const form = p.locator('.pd-tabs .el-tab-pane:visible .plg-card', { hasText: 'TCP 连通性' }).first()
  await form.locator('input').first().fill('127.0.0.1')
  const portInput = form.locator('input').nth(1)
  await portInput.fill(String(port))
  await form.locator('button', { hasText: '探测' }).click()
  await p.waitForTimeout(1500)
  const resultTxt = (await p.locator('.pd-tabs .el-tab-pane:visible').innerText()).replace(/\s+/g, ' ')
  h.check('Relay 卡片调用返回可达', /可达/.test(resultTxt) && /true/.test(resultTxt), resultTxt.slice(0, 200))

  // 已安装插件不依附市场；删除的只是隔离测试库里的仓库版本。
  const repoPath = '/api/v1/plugins/relay/relay-netprobe'
  const removed = await api('delete', repoPath + '?version=' + relayVer + '&arch=x86_64')
  h.check('从市场删除测试版本', removed.ok() && (await removed.json()).ok === true)
  const repo = await api('get', repoPath)
  h.check('市场已无该版本', repo.status() === 404 || !(await repo.json()).versions?.length)

  await p.goto(h.A + '/#/')
  const quick = p.locator('.quick-card', { hasText: 'Relay 本机插件' })
  await quick.waitFor()
  h.check('侧栏常驻显示 Relay 本机插件', await p.locator('aside.side').getByRole('menuitem', { name: 'Relay 本机插件' }).isVisible())
  const failList = (route) => route.fulfill({ status: 503, json: { error: '测试：本机列表暂不可用' } })
  await p.route('**' + RUNTIME, failList)
  await quick.click()
  await p.getByText('无法读取 Relay 本机插件').waitFor()
  h.check('本机列表读取失败不显示为空', !(await p.getByText('当前 Relay 尚未安装插件').isVisible()))
  await p.unroute('**' + RUNTIME, failList)
  await p.getByRole('button', { name: '重试', exact: true }).click()
  const localRow = p.getByRole('row').filter({ hasText: 'relay-netprobe' })
  await localRow.waitFor()
  h.check('市场无条目时本机仍显示已安装插件与活动版本', (await localRow.innerText()).includes(relayVer) &&
    (await localRow.innerText()).includes('已加载'))
  await h.shot(p, 'relay-local-plugins-list')

  const waitAbout = (page) => page.waitForResponse((r) => r.url().endsWith(LOCAL + '/call') &&
    r.request().method() === 'POST' && r.request().postDataJSON()?.op === 'about')
  const checkAbout = async (page, response, label) => {
    const r = await response
    const data = await r.json()
    const card = page.locator('.plg-card', { hasText: '插件信息' }).filter({ visible: true })
    await card.getByText('relay', { exact: true }).waitFor()
    h.check(label, r.ok() && data.ok === true && data.data.host_kind === 'relay' &&
      data.data.plugin_version === relayVer && (await card.innerText()).includes(relayVer), data)
  }
  const about = waitAbout(p)
  await localRow.getByRole('link', { name: '打开功能' }).click()
  await checkAbout(p, about, '从首页进入本机功能，about 响应渲染到卡片')
  h.check('本机功能使用独立深链', p.url().endsWith(LOCAL_PAGE + '?plugin=relay-netprobe'))
  await p.getByRole('button', { name: '使用说明' }).click()
  await p.getByRole('dialog', { name: /使用说明/ }).getByText('插件中心分类用例文档').waitFor()
  h.check('仓库删除后仍可读本机插件文档', true)
  await p.keyboard.press('Escape')
  await h.shot(p, 'relay-local-plugins-runtime')

  await p.getByText('插件管理', { exact: true }).click()
  await p.getByRole('button', { name: '停用…' }).click()
  await p.getByRole('button', { name: '确定', exact: true }).click()
  await p.getByText('插件已停用，仅可查看界面').waitFor()
  h.check('停用不移除插件，保留界面但禁用调用', await p.getByRole('button', { name: '探测', exact: true }).isDisabled())
  const resumed = waitAbout(p)
  await p.getByRole('button', { name: '启用', exact: true }).click()
  await checkAbout(p, resumed, '重新启用后恢复功能调用')
  await p.getByRole('button', { name: '返回已安装插件', exact: true }).click()
  await localRow.waitFor()
  h.check('返回已安装列表不经过市场', p.url().endsWith(LOCAL_PAGE))

  const readUser = 'relayviewer' + Date.now()
  const readPass = 'ReadOnlyRelay.01'
  const user = await api('post', '/api/v1/users', { username: readUser, password: readPass, role: 'viewer' })
  h.check('创建隔离只读账号', user.ok())
  const { ctx: viewerCtx, page: viewer, errs: viewerErrors } = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await viewer.goto(h.A + '/#/login')
  await viewer.locator('#af-user').fill(readUser)
  await viewer.locator('#af-pass').fill(readPass)
  await viewer.locator('#af-btn').click()
  await viewer.locator('.quick-card', { hasText: 'Relay 本机插件' }).click()
  const viewerAbout = waitAbout(viewer)
  await viewer.getByRole('row').filter({ hasText: 'relay-netprobe' }).getByRole('link', { name: '打开功能' }).click()
  await checkAbout(viewer, viewerAbout, '手机只读账号可从首页进入并调用已安装插件')
  const forbidden = await viewer.request.post(h.A + LOCAL + '/action', { data: { action: 'disable' } })
  h.check('只读账号无管理区，宿主拒绝生命周期写入', forbidden.status() === 403 &&
    (await viewer.getByText('插件管理', { exact: true }).count()) === 0)
  h.check('手机本机插件页无横向溢出', await viewer.locator('main').evaluate((el) => el.scrollWidth <= el.clientWidth + 1))
  h.check('只读界面无 JS 错误', viewerErrors.length === 0, viewerErrors)
  await h.shot(viewer, 'relay-local-plugins-viewer-phone')
  await viewerCtx.close()

  // ---------------- Client 插件：详情安装与使用说明 ----------------
  await p.goto(h.A + '/#/plugins?view=market&tab=client&sub=repo', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-kind-seg', { timeout: 25000 })
  await p.waitForSelector('.plg-table:visible tbody tr', { timeout: 25000 })
  await p.waitForTimeout(600)
  const clientRow = p.locator('.plg-table:visible tbody tr', { hasText: 'client-netprobe' }).first()
  h.check('Client 页签列出仓库插件', (await clientRow.count()) === 1, '')
  const clientBtns = (await clientRow.locator('button').allInnerTexts()).map((x) => x.trim())
  h.check('Client 行给复制安装命令', clientBtns.some((x) => x.includes('复制安装命令')), clientBtns)
  await clientRow.locator('a').first().click()
  await p.waitForSelector('.pd-tabs', { timeout: 20000 })
  await p.waitForTimeout(600)
  h.check('Client 详情页带类型标签',
    /Client 插件/.test(await p.locator('.pd-kind').innerText()), await p.locator('.pd-kind').innerText())
  await p.locator('.pd-tabs .el-tabs__item', { hasText: '安装与使用' }).click()
  await p.waitForTimeout(500)
  const guide = (await p.locator('.pd-guide').innerText()).replace(/\s+/g, ' ')
  h.check('Client 详情给安装命令与 CLI 用法',
    /rtunnel-client client-plugin install --id client-netprobe/.test(guide) &&
    /--atk-file/.test(guide) && /client-plugin call/.test(guide) &&
    guide.includes(new URL(h.A).origin), guide.slice(0, 200))
  await h.shot(p, 'plugin-center-client-detail')

  h.check('插件中心分类用例无 JS 错误', errs.length === 0, errs.slice(0, 3))

  // 清理隔离测试的本机插件与 Client 仓库版本。
  await api('post', LOCAL + '/action', { action: 'remove' })
  await api('delete', '/api/v1/plugins/client/client-netprobe?version=' + clientVer + '&arch=x86_64')
  await p.goto(h.A + LOCAL_PAGE)
  await p.getByText('当前 Relay 尚未安装插件').waitFor()
  h.check('真实空列表显示安装引导', await p.getByRole('button', { name: '浏览 Relay 插件市场' }).isVisible())
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

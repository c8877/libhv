// 插件中心三类插件：Relay 插件安装到本 relay 并在详情页操作界面，
// Client 插件详情页给安装命令与 CLI 用法，仓库按 kind 隔离。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')
const { commitBody } = require('../lib/plugin-v2')

const RELAY_SO = process.env.RELAY_PLUGIN_SO || path.resolve(__dirname,
  '../../../../build/rtunnel-x86_64-release-dynamic/plugins/relay/relay-netprobe/librelay-netprobe.so')
const CLIENT_SO = process.env.CLIENT_PLUGIN_SO || path.resolve(__dirname,
  '../../../../build/rtunnel-x86_64-release-dynamic/plugins/client/client-netprobe/libclient-netprobe.so')
const VER = '1.0.0'

;(async () => {
  if (!fs.existsSync(RELAY_SO) || !fs.existsSync(CLIENT_SO)) {
    h.skip('插件中心分类用例', '缺少 relay/client netprobe 构建产物')
    return h.finish()
  }
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  const api = (m, pth, data) => p.request[m](h.A + pth, data === undefined ? {} : { data })

  const commitPlugin = async (kind, id, so) => {
    const dir = 'plugins/_incoming/' + kind + '/uikind' + Date.now() + Math.random().toString(36).slice(2, 6)
    const up = await api('post', '/api/v1/plugins/upload/lib' + id + '.so?dir=' + encodeURIComponent(dir),
      fs.readFileSync(so))
    h.check(kind + ' 插件上传', up.status() === 200, up.status())
    const c = await (await api('post', '/api/v1/plugins/commit', commitBody({
      kind, id, version: VER, arch: 'x86_64', dir, name: kind + ' 探测（测试）',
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
  await p.waitForSelector('.plg-kind-tabs', { timeout: 25000 })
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

  // ---------------- Client 插件：详情安装与使用说明 ----------------
  await p.goto(h.A + '/#/plugins?view=market&tab=client&sub=repo', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-kind-tabs', { timeout: 25000 })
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

  // 清理：卸载 relay 本机插件并删掉仓库里的两个测试插件
  await api('post', '/api/v1/relay-plugins/relay-netprobe/action', { action: 'remove' })
  await api('delete', '/api/v1/plugins/relay/relay-netprobe?version=' + VER + '&arch=x86_64')
  await api('delete', '/api/v1/plugins/client/client-netprobe?version=' + VER + '&arch=x86_64')
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

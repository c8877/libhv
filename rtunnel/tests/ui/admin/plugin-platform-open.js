// 插件开放平台（P4）：开发者创建/成员/发布令牌、无审核权限深链回退、
// 开发者发布进入待审核、审核队列预览/驳回必填原因/批量通过、
// 发现页榜单切换与搜索、仓库筛选、详情评分提交/更新/删除与相似推荐、
// 推荐位与榜单/审核配置、类型/分类/标签别名与合并、手机端无横向滚动。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')
const { commitBody } = require('../lib/plugin-v2')

const SO = process.env.PLUGIN_SO || [
  path.resolve(__dirname, '../../../../build/plugins/agent/sysop-host/libsysop-host.so'),
  path.resolve(__dirname, '../../../../build/rtunnel-x86_64-release-dynamic/plugins/agent/sysop-host/libsysop-host.so'),
  path.resolve(__dirname, '../../../../build/rtunnel-x86_64-release-static/plugins/agent/sysop-host/libsysop-host.so'),
].find((x) => fs.existsSync(x)) || ''

async function loginAs(browser, user, pass) {
  const { page, ctx, errs } = await h.openPage(browser)
  await page.goto(h.A + '/#/login', { waitUntil: 'domcontentloaded' })
  await page.waitForSelector('#af-user', { timeout: 20000 })
  await page.fill('#af-user', user)
  await page.fill('#af-pass', pass)
  await page.click('#af-btn')
  await page.waitForTimeout(1200)
  return { page, ctx, errs }
}

;(async () => {
  if (!fs.existsSync(SO)) {
    h.skip('插件开放平台用例', '缺少 libsysop-host.so 构建产物')
    return h.finish()
  }
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  const adminReq = p.request
  const api = async (m, pth, data) => {
    const r = await adminReq[m](h.A + pth, data === undefined ? {} : { data })
    let body = null
    try { body = await r.json() } catch (e) {}
    return { status: r.status(), body }
  }
  const suffix = (Date.now().toString(36).slice(-5) + Math.random().toString(36).slice(2, 4)).replace(/[^a-z0-9]/g, '')
  const devkey = 'uidev' + suffix
  const idA = 'uip' + suffix + 'a'
  const idB = 'uip' + suffix + 'b'
  const idC = 'uip' + suffix + 'c'
  const typeKey = 'uit' + suffix
  const catKey = 'uic' + suffix
  const devUser = 'uidev' + suffix + 'u'
  const pass = 'pass12345'
  const comment5 = 'UI 评分测试 5 星 ' + suffix
  const alias = 'uial' + suffix

  // ---- 准备开发者账号（developer 角色，仅有 plugin.read/publish，无审核权限） ----
  h.check('创建 developer 账号', (await api('post', '/api/v1/users', { username: devUser, password: pass, role: 'developer' })).status === 200)
  const usersR = await api('get', '/api/v1/users')
  const usersArr = Array.isArray(usersR.body) ? usersR.body : ((usersR.body && usersR.body.items) || [])
  const devUserItem = usersArr.find((u) => u.username === devUser)
  h.check('账号列表包含测试开发者', !!devUserItem, usersArr.map((u) => u.username).slice(0, 8))

  // ---------------- 开发者管理 UI：创建 / 成员 / 发布令牌 ----------------
  await p.goto(h.A + '/#/plugins?view=developers', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.dev-pane', { timeout: 25000 })
  await p.waitForTimeout(600)
  await p.locator('.dev-bar button', { hasText: '新建开发者' }).click()
  const crDlg = p.locator('.el-dialog:visible')
  await crDlg.waitFor({ timeout: 8000 })
  await crDlg.locator('input[placeholder^="2-24"]').fill(devkey)
  await crDlg.locator('input[placeholder="显示名称"]').fill('UI 测试开发者 ' + suffix)
  await crDlg.locator('.el-dialog__footer button', { hasText: '创建' }).click()
  await p.waitForTimeout(1200)
  const devSearch = p.locator('.dev-bar .dev-q input, .dev-bar input[placeholder="搜索 devkey / 名称"]').first()
  await devSearch.fill(devkey)
  await devSearch.press('Enter')
  await p.waitForTimeout(900)
  const devRow = p.locator('.dev-table:visible tbody tr', { hasText: devkey }).first()
  h.check('新建开发者后出现在列表', (await devRow.count()) === 1, await p.locator('.dev-table:visible tbody').innerText().catch(() => ''))

  await devRow.locator('.dev-name a, .dev-name .el-link').first().click()
  const drawer = p.locator('.el-drawer:visible')
  await drawer.waitFor({ timeout: 8000 })
  await drawer.locator('.dev-desc').waitFor({ timeout: 8000 })
  const drawerTxt = (await drawer.innerText()).replace(/\s+/g, ' ')
  h.check('开发者详情显示 devkey/状态', drawerTxt.includes(devkey) && /正常|已认证/.test(drawerTxt), drawerTxt.slice(0, 160))

  // 成员：把 viewer 账号加为成员
  await drawer.locator('.el-tabs__item', { hasText: '成员' }).click()
  await p.waitForTimeout(400)
  const memberPane = drawer.locator('.el-tab-pane:visible')
  await memberPane.locator('.dev-add .el-select').first().click()
  await p.waitForTimeout(300)
  await p.locator('.el-select-dropdown__item:visible', { hasText: devUser }).first().click()
  await memberPane.locator('.dev-add button', { hasText: '添加成员' }).click()
  await p.waitForTimeout(1000)
  const memberRowTxt = (await memberPane.locator('.dev-table tbody').innerText().catch(() => '')).replace(/\s+/g, ' ')
  h.check('成员添加后列出该账号', memberRowTxt.includes(devUser), memberRowTxt.slice(0, 200))

  // 发布令牌：明文只显示一次
  await drawer.locator('.el-tabs__item', { hasText: '发布令牌' }).click()
  await p.waitForTimeout(400)
  const tokPane = drawer.locator('.el-tab-pane:visible')
  await tokPane.locator('input[placeholder="令牌名称"]').fill('uitest-token')
  await tokPane.locator('button', { hasText: '生成发布令牌' }).click()
  await p.waitForTimeout(1000)
  const tokAlert = tokPane.locator('.el-alert', { hasText: '发布令牌已生成' })
  h.check('发布令牌明文提示出现', (await tokAlert.count()) === 1, '')
  const plainToken = ((await tokPane.locator('.dev-token').innerText().catch(() => '')) || '').trim()
  h.check('发布令牌明文格式正确', /^atk-[0-9a-f]{64}$/.test(plainToken), plainToken.slice(0, 16))
  const devListR = await api('get', '/api/v1/plugin-developers?q=' + encodeURIComponent(devkey))
  const devInfo = ((devListR.body && devListR.body.items) || [])[0] || {}
  h.check('开发者列表返回测试开发者', devInfo.devkey === devkey, devInfo)
  const devDetail = await api('get', '/api/v1/plugin-developers/' + devInfo.id)
  h.check('开发者详情接口不返回令牌明文', !!devDetail.body && !JSON.stringify(devDetail.body).includes(plainToken), '')

  // 关闭再打开详情：明文不再展示
  await drawer.locator('.el-drawer__close-btn').click()
  await p.waitForTimeout(500)
  await p.locator('.dev-table:visible tbody tr', { hasText: devkey }).first()
    .locator('.dev-name a, .dev-name .el-link').first().click()
  await p.locator('.el-drawer:visible').waitFor({ timeout: 8000 })
  await p.locator('.el-drawer:visible .el-tabs__item', { hasText: '发布令牌' }).click()
  await p.waitForTimeout(500)
  const reopenedTxt = await p.locator('.el-drawer:visible').innerText()
  h.check('重新打开开发者详情不再显示明文', !reopenedTxt.includes(plainToken) &&
    (await p.locator('.el-drawer:visible .dev-token').count()) === 0, '')
  await p.locator('.el-drawer:visible .el-drawer__close-btn').click()
  await p.waitForTimeout(400)

  // ---------------- 开发者账号登录：提交进入待审核 + 无审核权限深链回退 ----------------
  const dp = await loginAs(b, devUser, pass)
  const devPage = dp.page
  h.check('开发者账号登录成功', !devPage.url().endsWith('#/login'), devPage.url())

  const makePending = async (pid, label) => {
    const dir = 'plugins/_incoming/agent/' + pid + '-' + suffix
    const up = await devPage.request.post(h.A + '/api/v1/plugins/upload/lib' + pid + '.so?dir=' + encodeURIComponent(dir), {
      data: fs.readFileSync(SO),
    })
    h.check(pid + ' 上传', up.status() === 200, up.status())
    const cm = await devPage.request.post(h.A + '/api/v1/plugins/commit', {
      data: commitBody({
        kind: 'agent', id: pid, name: label, version: '1.0.0', arch: 'x86_64', dir,
        description: '插件开放平台 UI 测试 ' + pid,
        changelog: 'platform-open ' + suffix + ' ' + pid,
        publisher: devkey, type: 'ops', category: 'system',
        tags: ['测试', '开放平台'], keywords: ['ui-open', pid], license: 'MIT',
        default_enabled: true,
      }),
    })
    let cb = {}
    try { cb = await cm.json() } catch (e) {}
    h.check(pid + ' 开发者提交进入待审核', cm.status() === 200 && cb.state === 'pending' && cb.ok === true, cb)
  }
  await makePending(idA, 'UI 插件 A ' + suffix)
  await makePending(idB, 'UI 插件 B ' + suffix)
  await makePending(idC, 'UI 插件 C ' + suffix)

  // 深链到无权限视图：审核
  await devPage.goto(h.A + '/#/plugins?view=review', { waitUntil: 'domcontentloaded' })
  await devPage.waitForSelector('.plg-views', { timeout: 25000 })
  await devPage.waitForTimeout(700)
  const notice = devPage.locator('.plg-notice')
  h.check('开发者深链审核视图回退并提示权限', (await notice.count()) === 1 &&
    (await notice.innerText()).includes('plugin.review'), await notice.innerText().catch(() => ''))
  const devViewTabs = (await devPage.locator('.plg-views .el-tabs__item').allInnerTexts()).map((x) => x.trim())
  h.check('开发者看不到审核/运营页签', !devViewTabs.includes('审核') &&
    !devViewTabs.includes('推荐与榜单') && !devViewTabs.includes('分类与标签'), devViewTabs)
  h.check('回退后停留在插件市场', /插件市场/.test(await devPage.locator('.plg-views .el-tabs__item.is-active').innerText()))

  await devPage.goto(h.A + '/#/plugins?view=recommendations', { waitUntil: 'domcontentloaded' })
  await devPage.waitForSelector('.plg-views', { timeout: 25000 })
  await devPage.waitForTimeout(500)
  const notice2 = devPage.locator('.plg-notice')
  h.check('开发者深链推荐配置提示 plugin.moderate', (await notice2.count()) === 1 &&
    (await notice2.innerText()).includes('plugin.moderate'), await notice2.innerText().catch(() => ''))

  await devPage.goto(h.A + '/#/plugins?view=market&tab=agent&sub=review', { waitUntil: 'domcontentloaded' })
  await devPage.waitForSelector('.rvq-pane', { timeout: 25000 })
  await devPage.waitForTimeout(800)
  const myRow = devPage.locator('.rvq-table tbody tr', { hasText: idA }).first()
  h.check('开发者的「我的发布」列出待审核提交', (await myRow.count()) === 1, '')
  const myRowTxt = (await myRow.innerText().catch(() => '')).replace(/\s+/g, ' ')
  h.check('无审核权限时行内没有通过/驳回操作',
    myRowTxt.includes('待审核') && !/通过|驳回/.test(myRowTxt), myRowTxt.slice(0, 200))
  h.check('开发者发布列表标注仅本人所属', /仅显示我所属开发者/.test(await devPage.locator('.rvq-bar').innerText()))
  dp.ctx.close()

  // ---------------- 管理员审核队列：预览 / 驳回必填原因 / 批量通过 ----------------
  await p.goto(h.A + '/#/plugins?view=review', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.rvq-pane', { timeout: 25000 })
  await p.waitForSelector('.rvq-table tbody tr', { timeout: 15000 })
  await p.waitForTimeout(700)
  const rowA = p.locator('.rvq-table tbody tr', { hasText: idA }).first()
  h.check('管理员审核队列列出待审核插件', (await rowA.count()) === 1 && (await p.locator('.rvq-table tbody tr', { hasText: idB }).count()) === 1, '')

  await rowA.locator('button', { hasText: '预览' }).click()
  const pvDrawer = p.locator('.el-drawer:visible')
  await pvDrawer.waitFor({ timeout: 8000 })
  await p.waitForTimeout(700)
  const pvTxt = (await pvDrawer.innerText()).replace(/\s+/g, ' ')
  h.check('预览抽屉显示元数据与 README', pvTxt.includes(idA) && pvTxt.includes('README') && pvTxt.includes('插件开放平台 UI 测试') && pvTxt.includes('操作'), pvTxt.slice(0, 260))
  await pvDrawer.locator('.el-drawer__close-btn').click()
  await p.waitForTimeout(500)

  // 驳回：不填原因被校验拦截，填写后成功
  await rowA.locator('button', { hasText: '驳回' }).click()
  const rjDlg = p.locator('.el-dialog:visible')
  await rjDlg.waitFor({ timeout: 8000 })
  await rjDlg.locator('.el-dialog__footer button', { hasText: '驳回' }).click()
  await p.waitForTimeout(400)
  const rjErr = (await rjDlg.locator('.el-form-item__error').allInnerTexts()).join(' ')
  h.check('驳回未填原因被校验拦截', /必须填写驳回原因/.test(rjErr), rjErr)
  const reason = 'UI 测试驳回：缺少使用场景说明 ' + suffix
  await rjDlg.locator('textarea').fill(reason)
  await rjDlg.locator('.el-dialog__footer button', { hasText: '驳回' }).click()
  await p.waitForTimeout(1200)
  const rejR = await api('get', '/api/v1/plugins/review/queue?state=rejected&page_size=100')
  const rejItem = ((rejR.body && rejR.body.items) || []).find((x) => x.plugin_id === idA && x.version === '1.0.0')
  h.check('驳回后状态与原因入库', !!rejItem && rejItem.state === 'rejected' && rejItem.reject_reason === reason, rejItem)

  // 批量勾选通过 idB/idC
  const rowB = p.locator('.rvq-table tbody tr', { hasText: idB }).first()
  const rowC = p.locator('.rvq-table tbody tr', { hasText: idC }).first()
  h.check('批量通过前 B/C 仍在待审核队列', (await rowB.count()) === 1 && (await rowC.count()) === 1, '')
  await rowB.locator('.el-checkbox').first().click()
  await rowC.locator('.el-checkbox').first().click()
  await p.waitForTimeout(300)
  const batchBtn = p.locator('.rvq-bar button', { hasText: '批量通过' })
  h.check('勾选后出现批量通过计数', (await batchBtn.innerText()).includes('2'), await batchBtn.innerText())
  await batchBtn.click()
  await p.locator('.el-message-box:visible button', { hasText: '确定' }).click()
  await p.waitForTimeout(1800)
  const pubR = await api('get', '/api/v1/plugins/review/queue?state=published&page_size=100')
  const pubItems = (pubR.body && pubR.body.items) || []
  h.check('批量通过后 B/C 均已发布', pubItems.some((x) => x.plugin_id === idB) && pubItems.some((x) => x.plugin_id === idC),
    pubItems.map((x) => x.plugin_id))

  // ---------------- 发现页榜单/搜索、仓库筛选、详情评分/相似推荐 ----------------
  await p.goto(h.A + '/#/plugins?view=market&tab=agent&sub=discover', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.disc-pane', { timeout: 25000 })
  await p.waitForSelector('.disc-table tbody tr', { timeout: 15000 })
  await p.waitForTimeout(600)
  const discRows0 = (await p.locator('.disc-table tbody tr').allInnerTexts()).join(' ')
  h.check('发现页榜单含已发布插件', discRows0.includes(idB) && discRows0.includes(idC), discRows0.slice(0, 160))
  const dimSeg = p.locator('.disc-pane .disc-sec-title .el-segmented').first()
  await dimSeg.locator('.el-segmented__item', { hasText: '评分' }).click()
  await p.waitForTimeout(900)
  await p.locator('.disc-bar .el-segmented .el-segmented__item', { hasText: '全部' }).click()
  await p.waitForTimeout(900)
  const rankApi = await api('get', '/api/v1/plugins/rankings?kind=agent&dimension=rating&window=all&page_size=100')
  const rankItems = (rankApi.body && rankApi.body.items) || []
  h.check('切换榜单维度/时间窗后接口返回对应排序结果', rankItems.some((x) => x.id === idB) && rankItems.some((x) => x.id === idC),
    rankItems.slice(0, 3))
  const discQ = p.locator('.disc-bar input[placeholder="搜索名称/ID/标签"]')
  await discQ.fill(idB)
  await discQ.press('Enter')
  await p.waitForTimeout(900)
  const discRows1 = (await p.locator('.disc-table tbody tr').allInnerTexts()).join(' ')
  h.check('榜单搜索按 ID 过滤', discRows1.includes(idB) && !discRows1.includes(idC) &&
    /共 1 个/.test(await p.locator('.disc-bar').innerText()), discRows1.slice(0, 160))
  await h.shot(p, 'plugin-open-discover')

  // 全部插件仓库筛选与分页
  await p.goto(h.A + '/#/plugins?view=market&tab=agent&sub=repo', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.repo-pane', { timeout: 25000 })
  await p.waitForSelector('.plg-table:visible tbody tr', { timeout: 15000 })
  await p.waitForTimeout(600)
  h.check('全部插件页有分页器', await p.locator('.repo-pane .el-pagination').count() > 0 && await p.locator('.repo-pane .el-pagination').isVisible(), '')
  const repoQ = p.locator('.repo-q input, input[placeholder="搜索名称/ID/标签/开发者"]').first()
  await repoQ.fill(idB)
  await repoQ.press('Enter')
  await p.waitForTimeout(900)
  const repoRowsTxt = (await p.locator('.plg-table:visible tbody tr').allInnerTexts()).join(' ')
  h.check('仓库搜索过滤出目标插件', repoRowsTxt.includes(idB) && !repoRowsTxt.includes(idC), repoRowsTxt.slice(0, 160))

  // 插件详情：概览 / 评分提交更新删除 / 相似推荐
  await p.goto(h.A + '/#/plugins/agent/' + idB, { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.pd-tabs', { timeout: 25000 })
  await p.waitForTimeout(700)
  const pdTabs = (await p.locator('.pd-tabs .el-tabs__item').allInnerTexts()).map((x) => x.trim())
  h.check('详情页签含概览/评分评论/相似推荐', ['概览', '版本', '说明', '评分与评论', '相似推荐'].every((x) => pdTabs.includes(x)), pdTabs)
  h.check('详情头部显示测试插件名称/ID 与开发者',
    (/UI 插件 B/.test(await p.locator('.panel-head h2').innerText().catch(() => ''))) &&
    (await p.locator('.pd-id').innerText().catch(() => '')).includes(idB) &&
    (await p.locator('.pd-summary').innerText().catch(() => '')).includes(devkey),
    { head: await p.locator('.panel-head h2').innerText().catch(() => ''), id: await p.locator('.pd-id').innerText().catch(() => '') })

  await p.locator('.pd-tabs .el-tabs__item', { hasText: '概览' }).click()
  await p.waitForTimeout(700)
  const pdOverview = (await p.locator('.pd-tabs .el-tab-pane:visible').innerText()).replace(/\s+/g, ' ')
  h.check('概览展示插件描述与开发者信息', pdOverview.includes('插件开放平台 UI 测试') && pdOverview.includes(devkey), pdOverview.slice(0, 200))

  await p.locator('.pd-tabs .el-tabs__item', { hasText: '评分与评论' }).click()
  await p.waitForSelector('.rev-card', { timeout: 15000 })
  await p.waitForTimeout(700)
  const revPane = p.locator('.pd-tabs .el-tab-pane:visible')
  await revPane.locator('.rev-form .el-rate__item').nth(4).click()
  await revPane.locator('.rev-form textarea').fill(comment5)
  await revPane.locator('.rev-form .rev-ver input').fill('1.0.0')
  await revPane.locator('.rev-form button', { hasText: '提交评分' }).click()
  await p.waitForTimeout(1200)
  h.check('提交评分后均分与人数更新', (await revPane.locator('.rev-avg').innerText()).trim() === '5.0' &&
    /评分人数\s*1/.test((await revPane.locator('.rev-card').first().innerText()).replace(/\s+/g, ' ')),
    await revPane.locator('.rev-card').first().innerText())
  await revPane.locator('.rev-table tbody tr', { hasText: comment5 }).first().waitFor({ timeout: 8000 })
  h.check('评论列表展示刚提交的评论', (await revPane.locator('.rev-table tbody').innerText()).includes(comment5), '')

  // 更新评分为 3 星
  await revPane.locator('.rev-form .el-rate__item').nth(2).click()
  await revPane.locator('.rev-form textarea').fill(comment5 + ' 更新')
  await revPane.locator('.rev-form button', { hasText: '更新评分' }).click()
  await p.waitForTimeout(1200)
  h.check('更新评分后均分变为 3.0', (await revPane.locator('.rev-avg').innerText()).trim() === '3.0',
    await revPane.locator('.rev-avg').innerText())
  h.check('评论内容更新且仍为一条', (await revPane.locator('.rev-table tbody').innerText()).includes(comment5 + ' 更新') &&
    (await revPane.locator('.rev-table tbody tr').count()) === 1, await revPane.locator('.rev-table tbody tr').count())

  // 删除我的评分
  await revPane.locator('.rev-form button', { hasText: '删除我的评分' }).click()
  await p.locator('.el-message-box:visible button', { hasText: '确定' }).click()
  await p.waitForTimeout(1000)
  h.check('删除评分后汇总回到 0.0 与空态', (await revPane.locator('.rev-avg').innerText()).trim() === '0.0' &&
    /还没有评论/.test(await revPane.locator('.rev-pane').innerText()), await revPane.locator('.rev-pane').innerText())

  await p.locator('.pd-tabs .el-tabs__item', { hasText: '相似推荐' }).click()
  await p.waitForTimeout(1200)
  const simPane = p.locator('.pd-tabs .el-tab-pane:visible')
  const simTxt = (await simPane.innerText()).replace(/\s+/g, ' ')
  h.check('相似推荐列出同标签/分类的其他插件', simTxt.includes(idC) && /相似度/.test(simTxt), simTxt.slice(0, 200))
  await h.shot(p, 'plugin-open-detail-reviews')

  // ---------------- 推荐位增删 + 榜单权重/审核模式保存 ----------------
  await p.goto(h.A + '/#/plugins?view=recommendations', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.rec-pane', { timeout: 25000 })
  await p.waitForTimeout(600)
  await p.locator('.rec-bar button', { hasText: '添加推荐' }).click()
  const recDlg = p.locator('.el-dialog:visible')
  await recDlg.waitFor({ timeout: 8000 })
  await p.waitForTimeout(500)
  // 插件下拉是对话框里的第三个 el-select（推荐位/插件类型/插件）
  await recDlg.locator('.el-select').nth(2).click()
  await p.waitForTimeout(400)
  await p.locator('.el-select-dropdown__item:visible', { hasText: idB }).first().click()
  await recDlg.locator('.el-dialog__footer button', { hasText: '保存' }).click()
  await p.waitForTimeout(1200)
  const recTable = p.locator('.rec-table:visible')
  await recTable.waitFor({ timeout: 8000 })
  const recRows = (await recTable.locator('tbody').innerText()).replace(/\s+/g, ' ')
  h.check('添加推荐后表格出现该插件', recRows.includes(idB), recRows.slice(0, 180))
  const recApi1 = await api('get', '/api/v1/plugins/recommended?slot=featured&kind=agent&limit=6')
  h.check('推荐接口首项为人工推荐', ((recApi1.body && recApi1.body.items) || []).some((x) => x.id === idB && x.source === 'manual'),
    (recApi1.body && recApi1.body.items || []).map((x) => [x.id, x.source]))

  const recRow = recTable.locator('tbody tr', { hasText: idB }).first()
  await recRow.locator('button', { hasText: '删除' }).click()
  await p.locator('.el-message-box:visible button', { hasText: '确定' }).click()
  await p.waitForTimeout(1000)
  const recRows2 = await p.locator('.rec-table:visible tbody').innerText().catch(() => '')
  h.check('删除推荐后行消失', !recRows2.includes(idB), recRows2.slice(0, 180))

  // 审核模式配置保存与还原
  const cfg0R = await api('get', '/api/v1/plugins/rank-config')
  const cfg0 = cfg0R.body || {}
  await p.locator('.rec-pane .el-tabs__item', { hasText: '榜单权重与审核模式' }).click()
  await p.waitForTimeout(600)
  const cfgPane = p.locator('.rec-pane .el-tab-pane:visible')
  const trustedRadio = cfgPane.locator('.el-radio', { hasText: '可信开发者直发' })
  await trustedRadio.locator('.el-radio__input').click()
  await p.waitForTimeout(300)
  h.check('审核模式单选可切换', /is-checked/.test((await trustedRadio.getAttribute('class')) || ''),
    await trustedRadio.getAttribute('class'))
  await cfgPane.locator('button', { hasText: '保存配置' }).click()
  await p.waitForTimeout(1200)
  const cfg1R = await api('get', '/api/v1/plugins/rank-config')
  h.check('保存审核模式为 trusted', cfg1R.body && cfg1R.body.review_mode === 'trusted', cfg1R.body && cfg1R.body.review_mode)
  await api('patch', '/api/v1/plugins/rank-config', {
    weights: cfg0.weights || {}, fallback: cfg0.fallback || {}, review_mode: cfg0.review_mode || 'always',
  })

  // ---------------- 字典维护：新建类型/分类、标签别名与合并 ----------------
  await p.goto(h.A + '/#/plugins?view=taxonomy', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.tx-pane', { timeout: 25000 })
  await p.waitForTimeout(700)
  const txPane = p.locator('.tx-pane')
  const txActive = () => txPane.locator('.el-tab-pane:visible')
  await txActive().locator('button', { hasText: '新建类型' }).click()
  let txDlg = p.locator('.el-dialog:visible')
  await txDlg.waitFor({ timeout: 8000 })
  await txDlg.locator('.el-form-item', { hasText: 'key' }).locator('input').first().fill(typeKey)
  await txDlg.locator('.el-form-item', { hasText: '名称' }).locator('input').first().fill('UI 测试类型 ' + suffix)
  await txDlg.locator('.el-dialog__footer button', { hasText: '保存' }).click()
  await p.waitForTimeout(1000)
  let txTxt = (await txActive().locator('.tx-table tbody').innerText().catch(() => '')).replace(/\s+/g, ' ')
  h.check('新建插件类型成功并展示', txTxt.includes(typeKey) && txTxt.includes('UI 测试类型'), txTxt.slice(0, 200))

  await txPane.locator('.el-tabs__item', { hasText: '功能分类' }).click()
  await p.waitForTimeout(400)
  await txActive().locator('button', { hasText: '新建分类' }).click()
  txDlg = p.locator('.el-dialog:visible')
  await txDlg.waitFor({ timeout: 8000 })
  await txDlg.locator('.el-form-item', { hasText: 'key' }).locator('input').first().fill(catKey)
  await txDlg.locator('.el-form-item', { hasText: '所属类型' }).locator('.el-select').click()
  await p.waitForTimeout(300)
  await p.locator('.el-select-dropdown__item:visible', { hasText: typeKey }).first().click()
  await txDlg.locator('.el-form-item', { hasText: '名称' }).locator('input').first().fill('UI 测试分类 ' + suffix)
  await txDlg.locator('.el-dialog__footer button', { hasText: '保存' }).click()
  await p.waitForTimeout(1000)
  txTxt = (await txActive().locator('.tx-table tbody').innerText().catch(() => '')).replace(/\s+/g, ' ')
  h.check('新建功能分类成功并归属类型', txTxt.includes(catKey) && txTxt.includes('UI 测试类型'), txTxt.slice(0, 200))

  await txPane.locator('.el-tabs__item', { hasText: '标签与别名' }).click()
  await p.waitForTimeout(500)
  const tagPane = txActive()
  await tagPane.locator('input[placeholder="legacy-tag"]').fill(alias)
  await tagPane.locator('.el-form-item', { hasText: '主标签' }).locator('.el-select').click()
  await p.waitForTimeout(300)
  await p.locator('.el-select-dropdown__item:visible', { hasText: '测试' }).first().click()
  await tagPane.locator('button', { hasText: '添加别名' }).click()
  await p.waitForTimeout(1000)
  const aliasTable = tagPane.locator('.tx-card').first()
  let aliasTxt = (await aliasTable.innerText()).replace(/\s+/g, ' ')
  h.check('添加标签别名后显示在列表', aliasTxt.includes(alias) && aliasTxt.includes('测试'), aliasTxt.slice(0, 220))
  await aliasTable.locator('tbody tr', { hasText: alias }).first().locator('button', { hasText: '删除' }).click()
  await p.locator('.el-message-box:visible button', { hasText: '确定' }).click()
  await p.waitForTimeout(900)
  aliasTxt = (await tagPane.locator('.tx-card').first().innerText()).replace(/\s+/g, ' ')
  h.check('删除标签别名后行消失', !aliasTxt.includes(alias), aliasTxt.slice(0, 180))

  // 合并：把「开放平台」合并到「测试」
  const mergeCard = tagPane.locator('.tx-card').nth(1)
  await mergeCard.locator('.el-form-item', { hasText: '从' }).locator('.el-select').click()
  await p.waitForTimeout(300)
  await p.locator('.el-select-dropdown__item:visible', { hasText: '开放平台' }).first().click()
  await mergeCard.locator('.el-form-item', { hasText: '到' }).locator('.el-select').click()
  await p.waitForTimeout(300)
  await p.locator('.el-select-dropdown__item:visible', { hasText: /^测试$/ }).first().click()
  await mergeCard.locator('button', { hasText: '合并' }).click()
  await p.locator('.el-message-box:visible button', { hasText: '确定' }).click()
  await p.waitForTimeout(1200)
  const taxR = await api('get', '/api/v1/plugin-taxonomy')
  const aliases = ((taxR.body && taxR.body.aliases) || [])
  const tagsNow = ((taxR.body && taxR.body.tags) || []).map((x) => x.tag || x)
  h.check('合并标签后旧标签成为别名且不再作为独立标签',
    aliases.some((x) => x.alias === '开放平台' && x.tag === '测试') && !tagsNow.includes('开放平台'), { aliases, tagsNow })
  const mergedAliasTxt = (await tagPane.locator('.tx-card').first().innerText()).replace(/\s+/g, ' ')
  h.check('合并结果在别名列表可见', mergedAliasTxt.includes('开放平台'), mergedAliasTxt.slice(0, 220))

  // ---------------- 手机端：发现页无横向滚动 ----------------
  const { page: mp, ctx: mctx, errs: merrs } = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await h.login(mp)
  await mp.goto(h.A + '/#/plugins?view=market&tab=agent&sub=discover', { waitUntil: 'domcontentloaded' })
  await mp.waitForSelector('.disc-pane', { timeout: 25000 })
  await mp.waitForSelector('.disc-table tbody tr', { timeout: 15000 })
  await mp.waitForTimeout(700)
  const overflow = await mp.evaluate(() => document.documentElement.scrollWidth - window.innerWidth)
  h.check('手机端发现页无横向溢出', overflow <= 2, overflow)
  await h.shot(mp, 'plugin-open-mobile-discover')
  await mctx.close()

  h.check('插件开放平台用例无 JS 错误', errs.length === 0, errs.slice(0, 3))
  h.check('开发者账号页面无 JS 错误', dp.errs.length === 0, dp.errs.slice(0, 3))
  h.check('手机端页面无 JS 错误', merrs.length === 0, merrs.slice(0, 3))

  // 清理测试插件版本（失败的版本不阻断收尾）
  for (const pid of [idA, idB, idC]) {
    await api('delete', '/api/v1/plugins/agent/' + pid + '?version=1.0.0&arch=x86_64')
  }
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

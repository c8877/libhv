// 管理台设备详情页总览：主 tab、KPI、吸顶、各 tab 渲染、电源确认、移动端。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { ctx, page: p, errs } = await h.openPage(b)
  let powerPosts = 0
  p.on('request', (r) => {
    if (r.method() === 'POST' && /\/power$/.test(r.url())) powerPosts++
  })

  await h.login(p)
  await h.openDevice(p)
  await p.waitForSelector('.ov-wrap', { timeout: 30000 })
  await p.waitForTimeout(8000)

  const tabs = await p.locator('.dev-tabs .el-tabs__item').allInnerTexts()
  h.check('四个主 tab', tabs.length === 4 && tabs[0] === '概览' &&
    tabs[2] === '能力' && tabs[3] === '插件' && !tabs.includes('串口'), tabs)

  const kpis = await p.locator('.ov-kpi').count()
  h.check('四个 KPI', kpis === 4, kpis)
  const kpiText = await p.locator('.ov-kpis').innerText()
  h.check('KPI 有数值',
    /CPU/.test(kpiText) && /%/.test(kpiText) && /负载/.test(kpiText) && /累计流量/.test(kpiText),
    kpiText.replace(/\n/g, ' ').slice(0, 160))

  const ovText = await p.locator('.ov-wrap').innerText()
  h.check('资源趋势卡', ovText.includes('资源趋势'), ovText.slice(0, 60))
  h.check('存储/系统卡',
    ovText.includes('存储') && ovText.includes('系统信息') &&
      !ovText.includes('当前无会话') && !ovText.includes('没有网卡信息'), ovText.slice(0, 160))
  h.check('概览不再平铺网卡/会话模块',
    (await p.locator('.ov-wrap .ov-card').evaluateAll((els) => els.map((e) => e.innerText)))
      .every((t) => !t.startsWith('网卡') && !t.startsWith('会话')))
  h.check('趋势图存在', (await p.locator('.ov-spark svg').count()) === 1)
  const cardBodies = await p.locator('.ov-wrap .el-card__body').evaluateAll((els) => els.map((el) => ({
    overflow: getComputedStyle(el).overflowY,
    over: el.scrollHeight - el.clientHeight,
  })))
  h.check('概览卡片不做页内二次滚动', cardBodies.length > 0 &&
    cardBodies.every((x) => x.overflow === 'visible' && x.over <= 2), cardBodies)

  // 系统信息：分组、标签不换行、一键复制（工单里要贴完整指纹）
  await p.waitForSelector('.sys-card .ov-kv', { timeout: 20000 })
  const sysGroups = (await p.locator('.sys-card .sys-sec').allInnerTexts()).map((x) => x.trim())
  h.check('系统信息分硬件/身份两组',
    sysGroups[0] === '硬件' && sysGroups[1] === '接入与身份' && sysGroups.length <= 3, sysGroups)
  const sysLabels = await p.locator('.sys-card .ov-kv .el-descriptions__label').evaluateAll((els) =>
    els.map((e) => ({ t: e.innerText.trim(), h: Math.round(e.getBoundingClientRect().height) })))
  h.check('系统信息标签不换行', sysLabels.every((x) => x.h <= 32), sysLabels)
  h.check('系统信息有采集时间', (await p.locator('.sys-card .sys-foot').innerText()).includes('采集'),
    await p.locator('.sys-card .sys-foot').innerText())
  await ctx.grantPermissions(['clipboard-read', 'clipboard-write'])
  await p.locator('.sys-card button', { hasText: '复制' }).click()
  await p.waitForTimeout(400)
  const sysClip = await p.evaluate(() => navigator.clipboard.readText())
  h.check('复制带完整指纹与关键字段',
    /^设备 \S+/.test(sysClip) && sysClip.includes('架构：') && sysClip.includes('mTLS：') &&
    (sysClip.match(/设备指纹：([0-9a-f]{32,})/) || [])[1] !== undefined,
    sysClip.slice(0, 140))

  // 摘要头与页签跟随页面滚动，不能吸顶固定
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '文件' }).click()
  await p.waitForTimeout(1200)
  await p.setViewportSize({ width: 1440, height: 360 })
  await p.evaluate(() => { const el = document.querySelector('.page'); if (el) el.scrollTop = 400 })
  await p.waitForTimeout(500)
  const headScroll = await p.evaluate(() => {
    const pg = document.querySelector('.page')
    const el = document.querySelector('.dev-sticky')
    return {
      pageScroll: Math.round(pg.scrollTop),
      headTop: Math.round(el.getBoundingClientRect().top),
      pos: getComputedStyle(el).position,
    }
  })
  h.check('摘要头随页面滚动',
    headScroll.pageScroll > 0 && headScroll.pos !== 'sticky' && headScroll.pos !== 'fixed' &&
      headScroll.headTop < 0, headScroll)
  await p.evaluate(() => { const el = document.querySelector('.page'); if (el) el.scrollTop = 0 })
  await p.waitForTimeout(300)
  await p.setViewportSize({ width: 1440, height: 1000 })
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '概览' }).click()
  await p.waitForTimeout(500)

  // 概览不再平铺网卡模块：从插件页进入网络，连接表由 sysinfo-net 渲染
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '插件' }).click()
  await p.waitForTimeout(1200)
  await p.locator('#tab-sysinfo-net').click()
  await p.waitForSelector('.plg-card .plg-table tbody tr', { timeout: 30000 })
  h.check('网络页可见', (await p.locator('.plg-view').count()) === 1 &&
    (await p.locator('.plg-plugins .el-tabs__item.is-active').innerText()).includes('网络'),
    await p.locator('.plg-plugins .el-tabs__item.is-active').innerText().catch(() => ''))
  h.check('连接表有数据', (await p.locator('.plg-card .plg-table tbody tr').count()) >= 1)

  await p.locator('.dev-tabs .el-tabs__item', { hasText: '文件' }).click()
  await p.waitForTimeout(2000)
  h.check('文件管理器', (await p.locator('.crumb').count()) > 0)

  // 能力：表单在抽屉里，点击能力列表打开，可见电源开关
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '能力' }).click()
  await p.waitForTimeout(900)
  h.check('能力表单默认不展开', (await p.locator('.el-drawer .caps-grid:visible').count()) === 0)
  h.check('能力页用 el-descriptions 展示', (await p.locator('.caps-kv.el-descriptions').count()) === 1)
  const capsKvText = await p.locator('.caps-kv').innerText()
  h.check('运行时配置并入描述列表',
    capsKvText.includes('运行时配置') && capsKvText.includes('已从文件加载'), capsKvText.replace(/\n/g, ' ').slice(0, 160))
  h.check('能力按用途分组展示',
    ['访问与终端', '升级与更新', '电源操作', '文件与数据', '串口白名单', '安全与平台'].every((t) => capsKvText.includes(t)),
    capsKvText.replace(/\n/g, ' ').slice(0, 200))
  h.check('能力分组内显示键值项',
    (await p.locator('.caps-kv .caps-cap .cap-k').count()) >= 8 &&
    (await p.locator('.caps-kv .cap-item').filter({ hasText: '转发端口' }).count()) === 1, '')
  const capsEntry = p.locator('.caps-cap.clickable').first()
  await capsEntry.click()
  await p.waitForSelector('.el-drawer .caps-grid', { timeout: 5000 })
  await p.waitForTimeout(300)
  h.check('点击能力列表抽屉展开表单', (await p.locator('.el-drawer .caps-grid').count()) === 1)
  const capsText = await p.locator('.el-drawer .caps-grid').innerText()
  h.check('重启/关机在能力配置里',
    capsText.includes('允许重启') && capsText.includes('允许关机'), capsText.replace(/\n/g, ' ').slice(0, 160))
  h.check('能力抽屉按用途分组',
    ['访问与终端', '升级与更新', '电源操作', '文件与数据', '串口白名单'].every((t) => capsText.includes(t)),
    capsText.replace(/\n/g, ' ').slice(0, 160))
  const capsSave = p.locator('.el-drawer .caps-actions button', { hasText: '保存并下发' })
  h.check('未修改时保存按钮禁用', await capsSave.isDisabled())
  const shellSwitch = p.locator('.el-drawer .el-form-item', { hasText: '允许 Shell' }).first().locator('.el-switch')
  await shellSwitch.click()
  h.check('修改后提示未保存并启用保存',
    (await p.locator('.el-drawer .caps-dirty').count()) === 1 && !(await capsSave.isDisabled()))
  await p.keyboard.press('Escape')
  await p.waitForSelector('.el-message-box', { timeout: 3000 })
  h.check('有未保存修改时关闭抽屉需要确认', (await p.locator('.el-message-box').innerText()).includes('未保存'))
  await p.locator('.el-message-box button', { hasText: '继续编辑' }).click()
  await p.waitForTimeout(300)
  h.check('继续编辑后抽屉保持打开', (await p.locator('.el-drawer .caps-grid:visible').count()) === 1)
  await p.locator('.el-drawer .caps-actions button', { hasText: '重置' }).click()
  h.check('重置后保存按钮恢复禁用', await capsSave.isDisabled())
  await p.keyboard.press('Escape')
  await p.waitForSelector('.el-drawer .caps-grid', { state: 'hidden', timeout: 4000 }).catch(() => {})
  h.check('无修改时关闭抽屉直接生效', (await p.locator('.el-drawer .caps-grid:visible').count()) === 0)
  await capsEntry.click()
  await p.waitForSelector('.el-drawer .caps-grid', { timeout: 5000 })
  h.check('再次点击能力列表可重新打开抽屉', (await p.locator('.el-drawer .caps-grid').count()) === 1)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(300)

  await p.locator('.dev-tabs .el-tabs__item', { hasText: '插件' }).click()
  await p.waitForTimeout(1200)
  await p.locator('#tab-sysinfo-metrics').click()
  await p.waitForTimeout(2000)
  h.check('监控曲线', (await p.locator('.chart-box canvas').count()) > 0)
  const sub = await p.locator('.plg-cats .el-segmented__item').allInnerTexts()
  h.check('监控分组', sub.length === 2 && sub[0].includes('采样曲线'), sub)
  await p.locator('.plg-cats .el-segmented__item', { hasText: '采样配置' }).click()
  await p.waitForTimeout(1200)
  h.check('采样配置表', (await p.locator('.feat-panel .el-table').count()) > 0)

  await p.locator('.dev-tabs .el-tabs__item', { hasText: '概览' }).click()
  await p.waitForTimeout(600)
  h.check('回到概览', await p.locator('.ov-wrap').isVisible())

  // 电源确认框必须输入 root 密码
  await p.locator('.dh-top button', { hasText: '更多' }).click()
  await p.waitForTimeout(300)
  const rb = p.locator('.el-dropdown-menu__item', { hasText: '重启设备' })
  h.check('重启菜单可用', (await rb.getAttribute('disabled')) === null)
  await rb.click()
  await p.waitForTimeout(700)
  const prompt = await p.evaluate(() => {
    const box = document.querySelector('.el-message-box')
    const input = box && box.querySelector('input')
    return { visible: !!box && box.getBoundingClientRect().width > 200, type: input ? input.type : '' }
  })
  h.check('电源确认框为密码输入', prompt.visible && prompt.type === 'password', prompt)
  await p.locator('.el-message-box__btns button', { hasText: '取消' }).click()
  await p.waitForTimeout(500)
  h.check('取消后不发送电源请求', powerPosts === 0, powerPosts)

  // 手机
  const state = await ctx.storageState()
  const { ctx: mctx, page: mp, errs: merrs } = await h.openPage(b, {
    storageState: state,
    viewport: { width: 390, height: 844 },
  })
  await mp.goto(h.A + '/#/agents/' + h.DEV)
  await mp.waitForSelector('.ov-wrap', { timeout: 30000 })
  await mp.waitForTimeout(1500)
  const mOver = await mp.evaluate(() => ({
    s: document.documentElement.scrollWidth,
    c: document.documentElement.clientWidth,
  }))
  h.check('手机无横向溢出', mOver.s <= mOver.c + 1, mOver)
  h.check('手机四个 KPI', (await mp.locator('.ov-kpi').count()) === 4)
  await mp.waitForSelector('.sys-card .ov-kv', { timeout: 20000 })
  const mSysLabels = await mp.locator('.sys-card .ov-kv .el-descriptions__label').evaluateAll((els) =>
    els.map((e) => ({ t: e.innerText.trim(), h: Math.round(e.getBoundingClientRect().height) })))
  h.check('手机系统信息标签不换行', mSysLabels.every((x) => x.h <= 32), mSysLabels)
  const mHeadTop = await mp.evaluate(() => Math.round(document.querySelector('.dev-head').getBoundingClientRect().top))
  h.check('手机摘要可见', mHeadTop >= 0, mHeadTop)
  // 手机平铺四个高频页签，其余（能力）在「更多」下拉里
  const mQuick = await mp.locator('.dev-tabbar > .dev-tab').allInnerTexts()
  h.check('手机平铺三个高频页签', mQuick.map((x) => x.trim()).join(',') === '概览,文件,插件', mQuick)
  await mp.locator('.dev-tabbar .dev-tab-more .dev-tab').click()
  await mp.waitForSelector('.el-dropdown-menu__item:visible', { timeout: 5000 })
  const moreItems = await mp.locator('.el-dropdown-menu:visible .el-dropdown-menu__item').allInnerTexts()
  h.check('更多里有能力且没有旧串口页签',
    moreItems.some((t) => t.trim() === '能力') && !moreItems.some((t) => t.trim() === '串口'), moreItems)
  await mp.keyboard.press('Escape')
  await mp.locator('.dev-tabbar > .dev-tab', { hasText: '插件' }).click()
  await mp.waitForTimeout(1500)
  h.check('手机插件页', (await mp.locator('.plg-view').count()) === 1)
  h.check('手机无 JS 错误', merrs.length === 0, merrs.slice(0, 3))
  await h.shot(mp, 'smoke-mobile')
  await mctx.close()

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

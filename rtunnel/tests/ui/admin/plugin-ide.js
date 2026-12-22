// 插件 IDE：三宿主 el-tabs 框架、5 步表单、宿主切换、校验、ops/卡片建模、生成预览、
// 生成文件列表、保存草稿、项目抽屉、下载触发与删除。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  await p.goto(h.A + '/#/plugins?view=develop&sub=ide')
  await p.waitForSelector('.plugin-ide', { timeout: 25000 })
  await p.waitForSelector('.host-tabs .el-tabs__item', { timeout: 15000 })
  await p.waitForTimeout(600)
  h.check('插件 IDE 页签可打开', p.url().includes('view=develop') && p.url().includes('sub=ide'), p.url())
  h.check('无只读提示（管理员可写）', (await p.locator('.ide-alert', { hasText: '当前账号没有' }).count()) === 0)

  // ---- 三宿主框架 ----
  const tabCount = await p.locator('.host-tabs .el-tabs__item').count()
  h.check('宿主框架用 el-tabs 组织三类宿主', tabCount === 3, tabCount)
  const segText = await p.locator('.host-tabs .el-tabs__nav').innerText()
  h.check('宿主页签含 Agent/Relay/Client', segText.includes('Agent 插件') && segText.includes('Relay 插件') && segText.includes('Client 插件'), segText)
  h.check('默认选中 Agent 页签', (await p.locator('.host-tabs .el-tabs__item.is-active').innerText()).includes('Agent 插件'))
  const hostText = await p.locator('.host-tabs .el-tab-pane:visible').innerText()
  for (const k of ['rtunnel/plugins/agent/', 'root_call 支持', 'stream 支持',
    'device.plugin.read（读 op/查看）']) {
    h.check('Agent 宿主页签包含: ' + k, hostText.includes(k), hostText.slice(0, 300))
  }
  h.check('同一时刻只显示当前宿主详情', !hostText.includes('rtunnel/plugins/relay/'), hostText.slice(0, 200))
  const stepsText = await p.locator('.ide-steps').innerText()
  for (const s of ['宿主与元数据', '需求分析', '功能建模 ops', '界面建模', '生成与下载']) {
    h.check('步骤包含: ' + s, stepsText.includes(s), stepsText)
  }
  h.check('主操作区步骤计数 1/5', (await p.locator('.ide-actions').innerText()).includes('步骤 1 / 5'))

  // 切换宿主页签：Relay 后显示 Relay 详情，再切回 Agent
  await p.locator('.host-tabs .el-tabs__item', { hasText: 'Relay 插件' }).click()
  await p.waitForTimeout(500)
  h.check('切换 Relay 页签后高亮 Relay', (await p.locator('.host-tabs .el-tabs__item.is-active').innerText()).includes('Relay 插件'))
  const relayText = await p.locator('.host-tabs .el-tab-pane:visible').innerText()
  h.check('Relay 页签显示 Relay 宿主详情', relayText.includes('rtunnel/plugins/relay/') && relayText.includes('rtunnel-relay'), relayText.slice(0, 300))
  h.check('Relay 页签标记能力差异', relayText.includes('root_call 不支持') && relayText.includes('stream 不支持'), relayText.slice(0, 400))
  await p.locator('.host-tabs .el-tabs__item', { hasText: 'Agent 插件' }).click()
  await p.waitForTimeout(400)
  h.check('切回 Agent 页签', (await p.locator('.host-tabs .el-tabs__item.is-active').innerText()).includes('Agent 插件'))

  // ---- 步骤 1：必填校验 ----
  await p.locator('.ide-actions button', { hasText: '下一步' }).click()
  await p.waitForTimeout(700)
  const errorCount = await p.locator('.el-form-item__error').count()
  h.check('必填项校验拦截下一步', errorCount >= 3, errorCount)
  h.check('校验失败停留在步骤 1', (await p.locator('.ide-actions').innerText()).includes('步骤 1 / 5'),
    await p.locator('.ide-actions').innerText())

  const itemByLabel = (label) => p.locator('.ide-form .el-form-item').filter({
    has: p.locator('.el-form-item__label', { hasText: label }),
  }).first()
  await itemByLabel('项目名称（草稿名）').locator('input').fill('UI 端到端演示')
  await itemByLabel('插件 ID').locator('input').fill('ui-demo')
  await itemByLabel('显示名称').locator('input').fill('UI 演示插件')
  await itemByLabel('插件描述').locator('textarea').fill('由 UI 用例创建的演示插件')
  await p.waitForTimeout(200)
  await p.locator('.ide-actions button', { hasText: '下一步' }).click()
  await p.waitForTimeout(700)
  h.check('metadata 通过进入步骤 2', (await p.locator('.ide-actions').innerText()).includes('步骤 2 / 5'),
    await p.locator('.ide-actions').innerText())

  // ---- 步骤 2：需求分析 ----
  await p.locator('.ide-section', { hasText: '需求分析' }).waitFor({ timeout: 5000 })
  await p.locator('.ide-form .el-form-item', { hasText: '需求背景' }).locator('textarea').fill('设备侧需要一个可验证的演示插件')
  await p.locator('.ide-form .el-form-item', { hasText: '目标' }).first().locator('textarea').fill('读取演示条目并展示概览')
  await p.locator('.ide-form .el-form-item', { hasText: '使用角色' }).locator('input').fill('设备管理员')
  await p.locator('.ide-actions button', { hasText: '下一步' }).click()
  await p.waitForTimeout(500)
  h.check('进入步骤 3 功能建模', (await p.locator('.ide-actions').innerText()).includes('步骤 3 / 5'),
    await p.locator('.ide-actions').innerText())

  // ---- 步骤 3：ops 建模 ----
  h.check('默认有 1 个操作', (await p.locator('.op-card').count()) === 1, await p.locator('.op-card').count())
  await p.locator('button', { hasText: '添加操作' }).click()
  await p.waitForTimeout(300)
  h.check('添加操作后 2 个', (await p.locator('.op-card').count()) === 2, await p.locator('.op-card').count())
  await p.locator('.op-card').nth(1).locator('button', { hasText: '删除' }).first().click()
  await p.waitForTimeout(300)
  h.check('删除操作后回到 1 个', (await p.locator('.op-card').count()) === 1, await p.locator('.op-card').count())
  // 给第一个操作添加参数并填写
  await p.locator('.op-card').first().locator('button', { hasText: '添加参数' }).click()
  await p.waitForTimeout(300)
  const prow = p.locator('.op-card').first().locator('.sub-row').first()
  await prow.locator('input[placeholder="参数名"]').fill('limit')
  await prow.locator('input[placeholder="参数说明"]').fill('最多返回条数')
  // 再见一个写操作，验证写操作与表单卡片绑定（警告应消失）
  await p.locator('button', { hasText: '添加操作' }).click()
  await p.waitForTimeout(300)
  const op2 = p.locator('.op-card').nth(1)
  await op2.locator('input[placeholder^="list_items"]').fill('do_thing')
  await op2.locator('.el-form-item', { hasText: '显示标题' }).locator('input').fill('执行写入')
  await op2.locator('.el-form-item', { hasText: '写操作' }).locator('.el-switch').click()
  await p.waitForTimeout(200)
  await p.locator('.ide-actions button', { hasText: '下一步' }).click()
  await p.waitForTimeout(500)
  h.check('进入步骤 4 界面建模', (await p.locator('.ide-actions').innerText()).includes('步骤 4 / 5'),
    await p.locator('.ide-actions').innerText())

  // ---- 步骤 4：界面卡片 ----
  h.check('默认有 1 张卡片', (await p.locator('.op-card').count()) === 1, await p.locator('.op-card').count())
  await p.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  h.check('添加卡片后 2 张', (await p.locator('.op-card').count()) === 2, await p.locator('.op-card').count())
  const card2 = p.locator('.op-card').nth(1)
  await card2.locator('.el-form-item', { hasText: '卡片类型' }).locator('.el-select').click()
  await p.waitForTimeout(400)
  await p.locator('.el-select-dropdown__item:visible', { hasText: '表单' }).first().click()
  await p.waitForTimeout(300)
  await card2.locator('.el-form-item', { hasText: '提交操作（submit）' }).locator('.el-select').click()
  await p.waitForTimeout(400)
  await p.locator('.el-select-dropdown__item:visible', { hasText: 'do_thing' }).first().click()
  await p.waitForTimeout(300)
  await p.locator('.ide-actions button', { hasText: '下一步' }).click()
  await p.waitForTimeout(500)
  h.check('进入步骤 5 生成与下载', (await p.locator('.ide-actions').innerText()).includes('步骤 5 / 5'),
    await p.locator('.ide-actions').innerText())
  h.check('未保存时显示下载提示', (await p.locator('.ide-download-hint').count()) === 1)

  // ---- 步骤 5：生成预览 ----
  await p.locator('.preview-head button', { hasText: '生成预览' }).click()
  await p.waitForSelector('.preview-desc', { timeout: 15000 })
  await p.waitForTimeout(500)
  const prevText = await p.locator('.plugin-ide').innerText()
  h.check('预览摘要含插件 ID', prevText.includes('ui-demo'))
  h.check('预览无错误告警', (await p.locator('.ide-alert').filter({ hasText: '失败' }).count()) === 0)
  const heads = await p.locator('.ide-collapse .el-collapse-item__header').allInnerTexts()
  const joined = heads.join(' | ')
  for (const f of ['AGENTS.md', 'docs/01-requirements.md', 'docs/03-design.md', 'docs/04-verification.md',
    'spec/plugin-model.json', 'plugins/agent/ui-demo/plugin.json', 'plugins/agent/ui-demo/ui-demo.cpp',
    'scripts/apply-to-libhv.sh', 'scripts/verify.sh']) {
    h.check('生成文件包含: ' + f, joined.includes(f), joined.slice(0, 400))
  }
  h.check('权限/数据流折叠项存在', joined.includes('权限、数据流与实现验证清单'), joined.slice(0, 200))
  // 需求文档默认展开并渲染内容
  const activeHeads = await p.locator('.ide-collapse .el-collapse-item.is-active .el-collapse-item__header').allInnerTexts()
  h.check('默认展开需求文档', activeHeads.some((t) => t.includes('docs/01-requirements.md')), activeHeads)
  const reqCode = await p.locator('.ide-collapse .el-collapse-item.is-active .ide-code').first().innerText()
  h.check('默认展开需求文档且含填写背景', reqCode.includes('设备侧需要一个可验证的演示插件'), reqCode.slice(0, 200))
  // 展开权限与验证清单
  await p.locator('.ide-collapse .el-collapse-item__header', { hasText: '权限、数据流与实现验证清单' }).click()
  await p.waitForTimeout(400)
  const anaText = await p.locator('.analysis-block').innerText()
  h.check('分析块含权限矩阵/数据流/验证清单',
    anaText.includes('权限矩阵') && anaText.includes('数据流') && anaText.includes('验证清单'), anaText.slice(0, 300))

  // ---- 保存草稿 + 下载触发 ----
  await p.locator('.ide-top-actions button', { hasText: '保存草稿' }).click()
  await p.waitForSelector('.el-message--success:has-text("草稿已保存")', { timeout: 12000 })
  const msg = await p.locator('.el-message', { hasText: '草稿已保存' }).last().innerText()
  h.check('保存草稿成功提示', msg.includes('草稿已保存'), msg)
  await p.waitForTimeout(400)
  h.check('保存后隐藏下载提示', (await p.locator('.ide-download-hint').count()) === 0)

  let dlUrl = ''
  p.context().on('request', (req) => {
    if (/\/api\/v1\/plugin-ide\/projects\/\d+\/download$/.test(req.url())) dlUrl = req.url()
  })
  await p.locator('.ide-actions button', { hasText: '下载项目包' }).click()
  await p.waitForTimeout(1200)
  h.check('下载按钮触发项目包请求', /\/download$/.test(dlUrl), dlUrl)

  // ---- 我的项目抽屉 ----
  await p.locator('.ide-top-actions button', { hasText: '我的项目' }).click()
  await p.waitForSelector('.el-drawer .proj-table', { timeout: 10000 })
  await p.waitForTimeout(600)
  const rows = p.locator('.el-drawer .proj-table .el-table__row')
  h.check('项目列表有刚保存的项目', (await rows.count()) >= 1, await rows.count())
  const rowText = await rows.first().innerText()
  h.check('项目行含项目名/插件/宿主', rowText.includes('UI 端到端演示') && rowText.includes('ui-demo') && rowText.includes('agent'), rowText)
  h.check('项目抽屉带分页', (await p.locator('.el-drawer .list-pager .el-pagination').count()) === 1)

  // 载入项目
  await rows.first().locator('button', { hasText: '载入' }).click()
  await p.waitForTimeout(900)
  const loadedName = await itemByLabel('项目名称（草稿名）').locator('input').inputValue()
  const loadedId = await itemByLabel('插件 ID').locator('input').inputValue()
  h.check('载入项目回填项目名', loadedName === 'UI 端到端演示', loadedName)
  h.check('载入项目回填插件 ID', loadedId === 'ui-demo', loadedId)

  // 删除项目
  await p.locator('.ide-top-actions button', { hasText: '我的项目' }).click()
  await p.waitForSelector('.el-drawer .proj-table', { timeout: 10000 })
  await p.waitForTimeout(600)
  await p.locator('.el-drawer .proj-table .el-table__row').first().locator('button', { hasText: '删除' }).click()
  await p.waitForSelector('.el-message-box', { timeout: 8000 })
  await p.locator('.el-message-box__btns .el-button--primary').click()
  await p.waitForTimeout(1000)
  const left = await p.locator('.el-drawer .proj-table .el-table__row').count()
  h.check('删除草稿后列表为空', left === 0, left)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(300)

  h.check('桌面端无 JS 错误', errs.length === 0, errs)

  // ---- 手机视口不横向溢出 ----
  const { page: m, errs: merrs } = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await h.login(m)
  await m.goto(h.A + '/#/plugins?view=develop&sub=ide')
  await m.waitForSelector('.host-tabs .el-tabs__item', { timeout: 20000 })
  await m.waitForTimeout(600)
  const mw = await m.evaluate(() => {
    const pane = document.querySelector('.host-tabs .el-tab-pane:not([style*="display: none"])')
    const row = pane && pane.querySelector('.host-desc .el-descriptions__table tr')
    return {
      sw: document.documentElement.scrollWidth,
      iw: window.innerWidth,
      tabs: document.querySelectorAll('.host-tabs .el-tabs__item').length,
      rowCells: row ? row.children.length : 0,
    }
  })
  h.check('手机端无横向溢出', mw.sw <= mw.iw + 1, mw)
  h.check('手机端宿主页签完整', mw.tabs === 3, mw)
  h.check('手机端宿主详情单列（每行标签+值）', mw.rowCells === 2, mw)
  h.check('手机端无 JS 错误', merrs.length === 0, merrs)

  await b.close()
  h.finish()
})()
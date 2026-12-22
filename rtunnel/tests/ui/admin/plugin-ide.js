// 插件 IDE：三宿主 el-tabs 框架、5 步表单、宿主切换、校验、ops/卡片建模、生成预览、
// 生成文件列表、保存草稿、项目抽屉、下载触发与删除。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  // ---- AI 辅助开发：mock 模型接口，验证生成/完善/错误提示与回填 ----
  const txResp = await p.request.get(h.A + '/api/v1/plugin-taxonomy')
  const tx = (await txResp.json()) || {}
  const txs = (tx.types || []).filter((t) => t.enabled !== false && t.key)
  const cats = (tx.categories || []).filter((c) => c.enabled !== false && c.key)
  const ptype = txs.length ? txs[0].key : 'tool'
  const cat = (cats.find((c) => c.type_key === ptype) || cats[0] || { key: 'other' }).key
  const AI_SPEC = {
    kind: 'agent',
    plugin: {
      id: 'ai-log-viewer', name: '日志查看器', version: '0.1.0', arch: 'all',
      description: '列出设备日志文件并查看最后 100 行', publisher: 'official',
      type: ptype, category: cat, tags: ['日志', '诊断'], keywords: ['log'], license: 'MIT',
      host_min: '1.6.220', default_enabled: false, changelog: '首个版本：AI 生成',
    },
    requirements: {
      background: '需要快速查看设备日志', goal: '列出并查看日志文件',
      users: '设备管理员', inputs: '关键字与文件名', outputs: '文件列表与日志内容',
      non_goals: '不修改日志', constraints: '只读', acceptance: '列表与查看结果正确',
      scenarios: ['列出日志文件', '查看选中文件尾部'],
    },
    capabilities: { root_call: false, background: false, persist_data: false, stream: false },
    ops: [
      { name: 'list_logs', title: '列出日志', description: '列出 /var/log 下的日志文件', write: false, timeout_ms: 9000,
        params: [{ name: 'keyword', type: 'string', desc: '关键字筛选', required: false }],
        returns: [{ key: 'items', type: 'array', desc: '日志文件列表' }] },
      { name: 'tail_log', title: '查看尾部', description: '查看选中文件最后 100 行', write: false, timeout_ms: 9000,
        params: [{ name: 'name', type: 'string', desc: '文件名', required: true }],
        returns: [{ key: 'lines', type: 'string', desc: '日志内容' }] },
    ],
    ui: {
      order: 100, category: '工具', title: '日志查看器',
      cards: [
        { id: 'overview', type: 'kv', title: '概览', load: 'list_logs', columns: 2,
          items: [{ label: '文件数', key: 'total', format: '' }] },
        { id: 'logs', type: 'table', title: '日志文件', load: 'list_logs', data_path: 'items',
          columns: [{ key: 'name', label: '名称', format: 'mono' }, { key: 'size', label: '大小', format: 'bytes' }] },
        { id: 'tail', type: 'form', title: '查看尾部', submit: 'tail_log', submit_text: '查看',
          show_result: true, result_title: '最后 100 行',
          fields: [{ key: 'name', label: '文件名', type: 'text', required: true, hint: '', options: [] }] },
      ],
    },
    verification: {
      notes: '本机编译并验证列表与查看',
      scenarios: [{ name: '查看日志', steps: ['打开页面', '选择文件查看'], expected: '显示最后 100 行' }],
    },
  }
  let aiFail = false
  let aiCalls = []
  let projectPosts = 0
  p.context().on('request', (req) => {
    if (req.method() === 'POST' && /\/api\/v1\/plugin-ide\/projects$/.test(req.url())) projectPosts++
  })
  await p.route('**/api/v1/plugin-ide/ai', async (route) => {
    const body = route.request().postDataJSON() || {}
    aiCalls.push(body)
    if (aiFail) {
      return route.fulfill({
        status: 503,
        contentType: 'application/json',
        body: JSON.stringify({ ok: false, error: '还没配置模型：请在「AI 助手 → 模型设置」里选一家服务商' }),
      })
    }
    const mode = body.mode || 'generate'
    const spec = JSON.parse(JSON.stringify(AI_SPEC))
    if (mode === 'refine') spec.plugin.description = 'AI 完善后的描述'
    return route.fulfill({
      status: 200,
      contentType: 'application/json',
      body: JSON.stringify({
        ok: true,
        model: 'fake-model',
        data: {
          mode, spec, analysis: { warnings: [] },
          summary: mode === 'refine' ? '已按草稿完善方案' : '已生成日志查看插件方案',
          notes: ['默认按 Agent 插件设计', '发布前请选择所属开发者'],
        },
      }),
    })
  })

  await p.goto(h.A + '/#/plugins?view=develop&sub=ide')
  await p.waitForSelector('.plugin-ide', { timeout: 25000 })
  await p.waitForSelector('.host-tabs .el-tabs__item', { timeout: 15000 })
  await p.waitForTimeout(600)
  h.check('插件 IDE 页签可打开', p.url().includes('view=develop') && p.url().includes('sub=ide'), p.url())
  h.check('无只读提示（管理员可写）', (await p.locator('.ide-alert', { hasText: '当前账号没有' }).count()) === 0)

  // ---- AI 辅助开发卡片 ----
  const ideItem = (label) => p.locator('.ide-form .el-form-item').filter({
    has: p.locator('.el-form-item__label', { hasText: label }),
  }).first()
  const aiCard = p.locator('.ide-ai')
  h.check('AI 辅助卡片可见', await aiCard.isVisible())
  h.check('AI 卡片头部说明', (await aiCard.innerText()).includes('AI 辅助开发'))
  const aiInput = aiCard.locator('textarea')
  h.check('AI 需求输入框存在', await aiInput.isVisible())
  const exBtns = aiCard.locator('.ide-ai-examples .el-button')
  h.check('AI 示例需求 3 条', (await exBtns.count()) === 3, await exBtns.count())
  const aiGenBtn = aiCard.locator('button', { hasText: 'AI 生成完整方案' })
  const aiRefBtn = aiCard.locator('button', { hasText: 'AI 完善当前草稿' })
  h.check('AI 生成按钮初始禁用', await aiGenBtn.isDisabled())
  h.check('AI 完善按钮初始禁用', await aiRefBtn.isDisabled())
  await exBtns.first().click()
  h.check('点击示例填入需求', (await aiInput.inputValue()).includes('/var/log'))
  h.check('填写需求后生成按钮可用', !(await aiGenBtn.isDisabled()))

  aiFail = true
  await aiGenBtn.click()
  await aiCard.locator('.ide-ai-alert.el-alert--error').waitFor({ timeout: 8000 })
  h.check('AI 未配置模型错误提示',
    (await aiCard.locator('.ide-ai-alert.el-alert--error').innerText()).includes('还没配置模型'),
    await aiCard.locator('.ide-ai-alert.el-alert--error').innerText())
  h.check('AI 失败不改动表单', (await ideItem('插件 ID').locator('input').inputValue()) === '')
  h.check('AI 请求携带 mode/intent/kind',
    aiCalls.length === 1 && aiCalls[0].mode === 'generate' && aiCalls[0].intent.includes('/var/log') &&
    aiCalls[0].kind === 'agent', aiCalls[0])

  aiFail = false
  await aiGenBtn.click()
  await aiCard.locator('.ide-ai-result .el-alert--success').waitFor({ timeout: 10000 })
  h.check('AI 生成成功摘要',
    (await aiCard.locator('.ide-ai-result .el-alert--success').innerText()).includes('已生成日志查看插件方案'),
    await aiCard.locator('.ide-ai-result .el-alert--success').innerText())
  h.check('AI 回填插件 ID/名称',
    (await ideItem('插件 ID').locator('input').inputValue()) === 'ai-log-viewer' &&
    (await ideItem('显示名称').locator('input').inputValue()) === '日志查看器',
    (await ideItem('插件 ID').locator('input').inputValue()) + ' / ' +
    (await ideItem('显示名称').locator('input').inputValue()))
  const aiResultText = await aiCard.innerText()
  h.check('AI 假设说明展示',
    aiResultText.includes('AI 假设与说明（2）') && aiResultText.includes('默认按 Agent 插件设计'), aiResultText.slice(0, 300))
  h.check('AI 方案提示展示', aiResultText.includes('方案提示（') && aiResultText.includes('official'),
    aiResultText.slice(0, 400))
  h.check('AI 生成不自动保存草稿', projectPosts === 0, projectPosts)
  h.check('AI 完成后出现查看预览按钮',
    (await aiCard.locator('button', { hasText: '查看生成预览' }).count()) === 1)
  await aiCard.locator('button', { hasText: '查看生成预览' }).click()
  await p.waitForSelector('.preview-desc', { timeout: 10000 })
  const aiPrevText = await p.locator('.plugin-ide').innerText()
  h.check('AI 结果可直达生成预览', aiPrevText.includes('ai-log-viewer') &&
    aiPrevText.includes('plugins/agent/ai-log-viewer/ai-log-viewer.cpp') &&
    (await p.locator('.ide-actions').innerText()).includes('步骤 5 / 5'),
    aiPrevText.slice(0, 300))

  // 完善当前草稿：携带当前 spec，回填并更新结果（回到第一步查看表单回填）
  await p.locator('.ide-steps .step-link', { hasText: '宿主与元数据' }).click()
  await p.waitForTimeout(400)
  await aiInput.fill('把插件描述写得更详细')
  aiCalls = []
  await aiRefBtn.click()
  await p.waitForFunction(() => {
    const el = document.querySelector('.ide-ai .ide-ai-result .el-alert--success')
    return el && el.innerText.includes('已按草稿完善方案')
  }, { timeout: 10000 })
  h.check('AI 完善请求携带当前草稿',
    aiCalls.length === 1 && aiCalls[0].mode === 'refine' && aiCalls[0].spec &&
    aiCalls[0].spec.plugin && aiCalls[0].spec.plugin.id === 'ai-log-viewer' &&
    Array.isArray(aiCalls[0].spec.ops) && aiCalls[0].spec.ops.length === 2,
    JSON.stringify(aiCalls[0]).slice(0, 300))
  h.check('AI 完善回填描述',
    (await ideItem('插件描述').locator('textarea').inputValue()) === 'AI 完善后的描述',
    await ideItem('插件描述').locator('textarea').inputValue())

  // 已有草稿时重新生成先确认覆盖
  await aiInput.fill('再生成一版')
  await aiGenBtn.click()
  await p.waitForSelector('.el-message-box', { timeout: 6000 })
  h.check('AI 覆盖草稿前弹出确认',
    (await p.locator('.el-message-box__title').innerText()).includes('AI 生成完整方案'),
    await p.locator('.el-message-box__title').innerText())
  const beforeCalls = aiCalls.length
  await p.locator('.el-message-box__btns .el-button--primary').click()
  await p.waitForFunction(() => {
    const el = document.querySelector('.ide-ai .ide-ai-result .el-alert--success')
    return el && el.innerText.includes('已生成日志查看插件方案')
  }, { timeout: 10000 })
  h.check('确认后执行 AI 生成',
    aiCalls.length > beforeCalls && aiCalls[aiCalls.length - 1].mode === 'generate', aiCalls.length)

  // 清空表单，回到后续用例的初始状态
  await p.locator('.ide-top-actions button', { hasText: '新建' }).click()
  await p.waitForSelector('.el-message-box', { timeout: 6000 })
  await p.locator('.el-message-box__btns .el-button--primary').click()
  await p.waitForTimeout(700)
  h.check('新建后清空 AI 结果',
    (await aiCard.locator('.ide-ai-result').count()) === 0 && (await aiInput.inputValue()) === '')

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
  const choose = async (sel, text) => {
    await sel.click()
    await p.waitForTimeout(300)
    await p.locator('.el-select-dropdown__item:visible').filter({ hasText: text }).first().click()
    await p.waitForTimeout(250)
  }
  const escRe = (s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')
  const cItem = (card, label) => card.locator('.el-form-item').filter({
    has: p.locator('.el-form-item__label', { hasText: new RegExp('^' + escRe(label) + '$') }),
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
  await cItem(card2, '卡片类型').locator('.el-select').click()
  await p.waitForTimeout(400)
  await p.locator('.el-select-dropdown__item:visible', { hasText: '表单' }).first().click()
  await p.waitForTimeout(300)
  await choose(cItem(card2, '提交操作（submit）').locator('.el-select'), 'do_thing')
  await cItem(card2, '展示方式（display）').locator('.el-select').click()
  await p.waitForTimeout(300)
  const formOpts = (await p.locator('.el-select-dropdown__item:visible').allInnerTexts()).join('|')
  await p.locator('.el-select-dropdown__item:visible', { hasText: '抽屉' }).first().click()
  h.check('表单卡片支持内联/抽屉展示', formOpts.includes('内联') && formOpts.includes('抽屉'), formOpts)
  await cItem(card2, '区域（region）').locator('.el-select').click()
  await p.waitForTimeout(300)
  const regionOpts = (await p.locator('.el-select-dropdown__item:visible').allInnerTexts()).join('|')
  await p.locator('.el-select-dropdown__item:visible', { hasText: '顶部' }).first().click()
  h.check('卡片通用 region 选项完整', ['主区', '顶部', '侧栏', '底栏'].every((x) => regionOpts.includes(x)), regionOpts)
  await cItem(card2, '不随页面刷新（no_refresh）').locator('.el-switch').click()
  await p.waitForTimeout(200)
  // 新增表格卡片，验证行选择、空数据文案、列宽/阈值与标签
  await p.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  const card3 = p.locator('.op-card').nth(2)
  await cItem(card3, '卡片类型').locator('.el-select').click()
  await p.waitForTimeout(400)
  const typeOpts = (await p.locator('.el-select-dropdown__item:visible').allInnerTexts()).join('|')
  h.check('卡片类型包含表格/文件管理/控制台',
    typeOpts.includes('table') && typeOpts.includes('文件管理') && typeOpts.includes('控制台'), typeOpts)
  await p.locator('.el-select-dropdown__item:visible', { hasText: '（table）' }).first().click()
  await p.waitForTimeout(300)
  await cItem(card3, '卡片 ID').locator('input').fill('items-tbl')
  await cItem(card3, '标题').locator('input').fill('条目表')
  await choose(cItem(card3, '绑定读取操作（load）').locator('.el-select'), 'list_items')
  await cItem(card3, '数据路径（data_path）').locator('input').fill('items')
  await cItem(card3, '空数据文案').locator('input').fill('暂无条目')
  await choose(cItem(card3, '行选择').locator('.el-select'), '单选')
  await cItem(card3, '行唯一键（select_key）').locator('input').fill('name')
  await cItem(card3, '默认选中首行').locator('.el-switch').click()
  const colRow = card3.locator('.field-row').first()
  await colRow.locator('input[placeholder="列 key"]').fill('name')
  await colRow.locator('input[placeholder="列名"]').fill('名称')
  const colNums = colRow.locator('.col-num')
  const colNumTexts = await colNums.allInnerTexts()
  h.check('列数值输入有可见前缀标签', colNumTexts.length === 4 &&
    ['最小宽', '固定宽', '警告', '危险'].every((t, i) => (colNumTexts[i] || '').includes(t)),
    colNumTexts)
  await colNums.nth(0).locator('input').fill('120')
  await colNums.nth(1).locator('input').fill('160')
  await colNums.nth(2).locator('input').fill('80')
  await colNums.nth(3).locator('input').fill('90')
  // 文件管理卡片：不绑定 op，用表格 select_key 联动
  await p.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  const card4 = p.locator('.op-card').nth(3)
  await choose(cItem(card4, '卡片类型').locator('.el-select'), '文件管理')
  await cItem(card4, '卡片 ID').locator('input').fill('files-fs')
  await cItem(card4, '标题').locator('input').fill('文件管理')
  await cItem(card4, '路径来源字段（path_from_sel）').locator('input').fill('name')
  h.check('文件管理卡片提示复用宿主 FileManagerCard',
    (await card4.innerText()).includes('FileManagerCard'))
  // 控制台卡片：绑定 load/submit 与输出路径
  await p.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  const card5 = p.locator('.op-card').nth(4)
  await choose(cItem(card5, '卡片类型').locator('.el-select'), '控制台')
  await cItem(card5, '卡片 ID').locator('input').fill('diag-con')
  await cItem(card5, '标题').locator('input').fill('诊断控制台')
  await choose(cItem(card5, '刷新读取操作（load）').locator('.el-select'), 'list_items')
  await choose(cItem(card5, '执行操作（submit）').locator('.el-select'), 'do_thing')
  await cItem(card5, '结果文本路径（result_path）').locator('input').fill('items')
  await cItem(card5, '结果标题').locator('input').fill('输出')
  await cItem(card5, '空输出文案').locator('input').fill('暂无输出')
  await h.shot(p, 'plugin-ide-step4')
  await p.locator('.ide-actions button', { hasText: '下一步' }).click()
  await p.waitForTimeout(500)
  h.check('进入步骤 5 生成与下载', (await p.locator('.ide-actions').innerText()).includes('步骤 5 / 5'),
    await p.locator('.ide-actions').innerText())
  h.check('未保存时显示下载提示', (await p.locator('.ide-download-hint').count()) === 1)

  // ---- 步骤 5：实现源码（载入骨架 / 手写实现覆盖 cpp） ----
  const srcSec = p.locator('.ide-section', { hasText: '实现源码（可选）' })
  await srcSec.locator('button', { hasText: '载入当前骨架' }).click()
  await p.waitForFunction(() => {
    const ta = document.querySelector('.ide-source-edit textarea')
    return ta && ta.value.includes('rt_plugin_entry')
  }, { timeout: 15000 })
  const skel = await p.locator('.ide-source-edit textarea').inputValue()
  h.check('载入当前骨架生成 ABI3 源码', skel.includes('rt_plugin_entry') && skel.includes('RT_PLUGIN_INVOKE') &&
    skel.includes('list_items'), skel.slice(0, 120))
  const CUSTOM_SRC = '#include "rt_plugin.h"\nextern "C" int rt_plugin_entry(const rt_plugin_api* a) { (void)a; return 0; }\nRT_PLUGIN_INVOKE(runPlugin, "custom failure")\n'
  await p.locator('.ide-source-edit textarea').fill(CUSTOM_SRC)
  h.check('实现源码字符计数显示', (await srcSec.innerText()).includes('已填写 ' + CUSTOM_SRC.length + ' 字符'),
    await srcSec.innerText())
  await p.locator('.ide-actions button', { hasText: '生成预览' }).click()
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
  // 预览中的 C++ 源码使用填写的实现
  const cppItem = p.locator('.ide-collapse .el-collapse-item').filter({
    hasText: 'plugins/agent/ui-demo/ui-demo.cpp',
  }).first()
  await cppItem.locator('.el-collapse-item__header').click()
  await p.waitForTimeout(400)
  const cppText = await cppItem.locator('.ide-code').innerText()
  h.check('预览 C++ 使用填写的实现源码',
    cppText.includes('custom failure') && cppText.includes('rt_plugin_entry') && !cppText.includes('TODO'),
    cppText.slice(0, 160))
  await h.shot(p, 'plugin-ide-step5')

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
  await p.locator('.ide-steps .step-link', { hasText: '界面建模' }).click()
  await p.waitForTimeout(500)
  const loadedTbl = p.locator('.op-card').nth(2)
  h.check('载入项目回填表格行选择/列配置',
    (await loadedTbl.locator('.el-form-item', { hasText: '行唯一键（select_key）' }).locator('input').inputValue()) === 'name' &&
    (await loadedTbl.locator('.col-num').nth(1).locator('input').inputValue()) === '160',
    await loadedTbl.innerText().then((x) => x.slice(0, 200)))
  const loadedFs = p.locator('.op-card').nth(3)
  h.check('载入项目回填 fs 卡片',
    (await loadedFs.locator('.el-form-item', { hasText: '路径来源字段（path_from_sel）' }).locator('input').inputValue()) === 'name')
  await p.locator('.ide-steps .step-link', { hasText: '生成与下载' }).click()
  await p.waitForTimeout(500)
  h.check('载入项目回填实现源码', (await p.locator('.ide-source-edit textarea').inputValue()) === CUSTOM_SRC)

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

  // ---- 多页签项目载入：提示只编辑首页签，卡片扁平合并 ----
  const navSpec = {
    kind: 'agent',
    plugin: {
      id: 'nav-demo', name: '多页签演示', version: '0.1.0', arch: 'all',
      description: '多页签载入测试', publisher: 'acme', type: ptype, category: cat,
      tags: [], keywords: [], license: 'MIT', host_min: '1.6.220',
      default_enabled: false, changelog: 'v1',
    },
    requirements: {
      background: '测试多页签', goal: '测试多页签载入', users: '管理员', inputs: '无',
      outputs: '卡片', acceptance: '载入后卡片合并', constraints: '无', non_goals: '无',
    },
    capabilities: { root_call: false, background: false, persist_data: false, stream: false },
    ops: [{ name: 'list_items', title: '列表', description: '列出条目', write: false, timeout_ms: 9000,
      params: [], returns: [{ key: 'items', type: 'array', desc: '条目' }] }],
    ui: {
      title: '多页签演示', category: '工具', order: 100,
      nav: [
        { id: 'files', label: '文件', cards: [
          { id: 'c1', type: 'kv', title: '概览', load: 'list_items', columns: 2,
            items: [{ label: '条目', key: 'items' }] }] },
        { id: 'diag', label: '诊断', cards: [
          { id: 'c2', type: 'text', title: '文本', load: 'list_items', key: 'text' }] },
      ],
    },
    verification: { notes: '', scenarios: [] },
  }
  const pr = await p.request.post(h.A + '/api/v1/plugin-ide/projects', {
    data: { project_name: '多页签测试', spec: navSpec },
  })
  h.check('接口创建多页签项目', pr.status() === 200, pr.status())
  await p.locator('.ide-top-actions button', { hasText: '我的项目' }).click()
  await p.waitForSelector('.el-drawer .proj-table', { timeout: 10000 })
  await p.waitForTimeout(500)
  const navRow = p.locator('.el-drawer .proj-table .el-table__row', { hasText: '多页签测试' }).first()
  await navRow.locator('button', { hasText: '载入' }).click()
  await p.waitForTimeout(900)
  const navWarn = (await p.locator('.el-message').allInnerTexts()).join(' | ')
  h.check('载入多页签项目提示只编辑单页签', /当前表单只编辑单页签/.test(navWarn), navWarn)
  await p.locator('.ide-steps .step-link', { hasText: '界面建模' }).click()
  await p.waitForTimeout(400)
  h.check('多页签卡片扁平合并到表单', (await p.locator('.op-card').count()) === 2,
    await p.locator('.op-card').count())
  await p.setViewportSize({ width: 390, height: 844 })
  await p.waitForTimeout(500)
  const mStep = await p.evaluate(() => ({ sw: document.documentElement.scrollWidth, iw: window.innerWidth }))
  h.check('手机端卡片表单无横向溢出', mStep.sw <= mStep.iw + 1, mStep)
  await h.shot(p, 'plugin-ide-mobile-step4')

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
  const aiM = await m.evaluate(() => {
    const card = document.querySelector('.ide-ai')
    if (!card) return { ok: false }
    const r = card.getBoundingClientRect()
    return {
      ok: true, width: Math.round(r.width), vw: window.innerWidth,
      btns: card.querySelectorAll('.ide-ai-actions .el-button').length,
      exBtns: card.querySelectorAll('.ide-ai-examples .el-button').length,
      textarea: !!card.querySelector('textarea'),
      overflow: card.scrollWidth <= card.clientWidth + 1,
    }
  })
  h.check('手机端 AI 卡片可见且不溢出',
    aiM.ok && aiM.textarea && aiM.exBtns === 3 && aiM.overflow && aiM.width <= aiM.vw, aiM)
  h.check('手机端宿主详情单列（每行标签+值）', mw.rowCells === 2, mw)
  h.check('手机端无 JS 错误', merrs.length === 0, merrs)

  await b.close()
  h.finish()
})()
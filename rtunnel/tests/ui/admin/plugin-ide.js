// 插件 IDE：三宿主 el-tabs 框架、5 步表单、宿主切换、校验、ops/卡片建模、生成预览、
// 生成文件列表、保存草稿、项目抽屉、下载触发与删除。
const h = require('../lib/harness')

async function openWorkspaceMenuItem(page, label) {
  await page.getByRole('button', { name: '更多工具', exact: true }).click()
  await page.getByRole('menuitem', { name: label, exact: true }).click()
}

function targetConfigButton(page) {
  return page.locator('.ide-chat-composer .ide-target-summary').getByRole('button')
}

async function shotIde(page, name) {
  await page.locator('.el-message').filter({ hasText: /^已登录$/ }).waitFor({ state: 'hidden' })
  await page.screenshot({ path: h.ART + '/plugin-ide-' + name + '.png', animations: 'disabled' })
}

async function checkFocusedChat(page, name) {
  await page.locator('.plugin-ide.ide-focus-mode .ide-conversation.is-focused').waitFor({ state: 'visible' })
  const fit = await page.locator('.ide-conversation').evaluate(card => {
    const main = card.closest('#main')
    const bounds = main.getBoundingClientRect()
    const css = getComputedStyle(main)
    const panel = card.getBoundingClientRect()
    const body = card.querySelector('.el-card__body')
    const actions = card.querySelector('.ide-chat-actions').getBoundingClientRect()
    return {
      top: panel.top - (bounds.top + parseFloat(css.paddingTop)),
      left: panel.left - (bounds.left + parseFloat(css.paddingLeft)),
      right: bounds.left + main.clientWidth - parseFloat(css.paddingRight) - panel.right,
      bottom: bounds.top + main.clientHeight - parseFloat(css.paddingBottom) - panel.bottom,
      composerGap: panel.bottom - actions.bottom,
      overflow: body.scrollWidth - body.clientWidth,
      nestedScroll: [getComputedStyle(body).overflowY, getComputedStyle(card.querySelector('.ide-chat-messages') || body).overflowY],
    }
  })
  h.check(name + ' 放大会话占满主内容区，输入区位于底部且无内层滚动',
    [fit.top, fit.left, fit.right, fit.bottom].every(n => Math.abs(n) <= 2) && fit.composerGap <= 22 &&
    fit.overflow <= 1 && fit.nestedScroll.every(mode => mode !== 'auto' && mode !== 'scroll'), fit)
}

async function pasteScreenshot(page, dataUrl) {
  await page.evaluate(async url => {
    const blob = await (await fetch(url)).blob()
    await navigator.clipboard.write([new ClipboardItem({ [blob.type]: blob })])
  }, dataUrl)
  await page.keyboard.press('Control+V')
}

;(async () => {
  const b = await h.launch()
  const { page: p, errs, ctx: pctx } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await pctx.grantPermissions(['clipboard-read', 'clipboard-write']).catch(() => {})
  await h.login(p)

  // ---- 插件 IDE 演示 spec（接口创建项目与手机端历史用） ----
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
  // ---- 设备编程 Agent 目标配置：mock targets，验证模型下拉可选与切换 Agent 联动 ----
  const MODEL_OPTS = {
    codebuddy: ['hy4std', 'deepseek-v4.1-flash', 'deepseek-v4-pro', 'minimax-m4', 'glm-5.4'],
    kimi: [
      { value: 'deepseek/deepseek-flash', label: 'DeepSeek V4.1 Flash（deepseek/deepseek-flash）' },
      { value: 'kimi-code/k3.1-pro', label: 'Kimi K3.1 Pro（kimi-code/k3.1-pro）' },
    ],
    deepseek: [
      { value: 'deepseek-flash', label: 'DeepSeek V4.1 Flash（deepseek-flash）' },
      { value: 'deepseek-v4-pro', label: 'DeepSeek V4 Pro（deepseek-v4-pro）' },
    ],
  }
  const mkModels = (agent) => (MODEL_OPTS[agent] || []).map((m) =>
    typeof m === 'string' ? { value: m, label: m } : { value: m.value, label: m.label })
  const DEFAULT_MODEL = { codebuddy: 'deepseek-v4.1-flash', kimi: 'kimi-code/k3.1-pro', deepseek: 'deepseek-flash', custom: '' }
  const PERMISSIONS = { codebuddy: ['acceptEdits', 'plan'], kimi: ['auto', 'plan'], deepseek: ['read-only', 'workspace-write'] }
  const MODES = {
    codebuddy: [['cli', '标准模式（cli）'], ['ptc', 'PTC 模式（ptc）'], ['minimal', '极简模式（minimal）'], ['create', '创造模式（create）']],
    kimi: [],
    deepseek: [['standard', '标准模式（standard）'], ['chat', '对话模式（chat）'], ['ptc', 'PTC 模式（ptc）'], ['minimal', '极简模式（minimal）'], ['cordis', 'Cordis 模式（cordis）']],
  }
  const targetAgent = (agent, extra) => Object.assign({
    agent, available: true, version: '1.0.0', installed_version: '1.0.0', managed: true,
    command: agent + '-cli', resolved: '/usr/local/bin/' + agent + '-cli',
    model: DEFAULT_MODEL[agent] || '', models: mkModels(agent),
    modes: (MODES[agent] || []).map(([value, label]) => ({ value, label })),
    permissions: (PERMISSIONS[agent] || []).map(value => ({ value, label: value })),
    default: agent === 'codebuddy', install_package: agent + '-pkg',
  }, extra || {})
  let targetsWithDev = 0
  let savedTarget = { devid: '', agent: '', model: '', mode: '', permission_mode: '' }
  const targetPuts = []
  await p.route('**/api/v1/plugin-ide/target', async (route) => {
    if (route.request().method() === 'PUT') {
      const b = route.request().postDataJSON() || {}
      savedTarget = {
        devid: b.devid || '', agent: b.agent || '', model: b.model || '',
        mode: b.mode || '', permission_mode: b.permission_mode || '',
      }
      targetPuts.push(savedTarget)
    }
    return route.fulfill({
      status: 200, contentType: 'application/json',
      body: JSON.stringify({ ok: true, data: savedTarget }),
    })
  })
  await p.route('**/api/v1/plugin-ide/targets**', async (route) => {
    const u = new URL(route.request().url())
    const devid = u.searchParams.get('devid') || ''
    const devices = [
      { devid: 'dev1', name: '测试设备', online: true, version: '1.6.253' },
      { devid: 'dev2', name: '备用设备', online: false, version: '1.6.250' },
    ]
    if (!devid) {
      return route.fulfill({
        status: 200, contentType: 'application/json',
        body: JSON.stringify({ ok: true, data: { devices, devid: '', agents: [], default_agent: '', probe_error: '' } }),
      })
    }
    targetsWithDev++
    return route.fulfill({
      status: 200, contentType: 'application/json',
      body: JSON.stringify({
        ok: true,
        data: {
          devices, devid, default_agent: 'codebuddy', probe_error: '',
          agents: [
            targetAgent('codebuddy'),
            targetAgent('kimi'),
            targetAgent('deepseek'),
            targetAgent('custom', { available: false, command: '/bin/sh', model: '', models: [] }),
          ],
        },
      }),
    })
  })
  const pipelineStarts = []
  const clarification = '请补充要读取的日志目录和最大行数。'
  const plannedStages = ['generate', 'skeleton', 'develop', 'verify', 'compile', 'package', 'publish', 'deploy']
  await p.route('**/api/v1/plugin-ide/projects/*/messages?**', async route => {
    const first = pipelineStarts[0]
    const request = route.request()
    if (request.method() !== 'GET' || !first || request.url().split('/messages?')[0] !== first.url.slice(0, -'/pipeline'.length))
      return route.continue()
    const upstream = await route.fetch()
    if (!upstream.ok()) return route.fulfill({ response: upstream })
    const body = await upstream.json()
    if (body.data?.items) {
      body.data.items.unshift({ id: 910258, project_id: Number(first.url.split('/').at(-2)), role: 'assistant',
        source: 'pipeline', kind: 'clarification', text: clarification, ts_ms: Date.now(),
        meta: { stage: 'generate', session_status: 'new' } })
      body.data.total++
    }
    return route.fulfill({ response: upstream, json: body })
  })
  await p.route('**/api/v1/plugin-ide/projects/*/pipeline', async (route) => {
    if (route.request().method() === 'POST') {
      pipelineStarts.push({ url: route.request().url(), body: route.request().postDataJSON() || {} })
      return route.fulfill({
        status: 200, contentType: 'application/json',
        body: JSON.stringify({ ok: true, data: { job_id: pipelineStarts.length === 1 ? 910258 : 910259, stages: plannedStages } }),
      })
    }
    return route.continue()
  })
  await p.route('**/api/v1/plugin-ide/pipeline/*', async (route) => {
    if (route.request().method() === 'GET') {
      const jobId = Number(route.request().url().split('/').at(-1))
      const pending = jobId === 910258
      const project = pending ? pipelineStarts[0] : pipelineStarts.at(-1)
      return route.fulfill({
        status: 200, contentType: 'application/json',
        body: JSON.stringify({
          ok: true,
          data: {
            id: jobId, project_id: Number(project?.url.split('/').at(-2) || 0), status: pending ? 'needs_confirmation' : 'failed', stage: 'generate',
            target: {
              devid: 'dev1', agent: 'codebuddy', model: 'deepseek-v4.1-flash',
              mode: 'create', permission_mode: 'acceptEdits',
            },
            stages: pending ? [{ name: 'generate', status: 'needs_confirmation', detail: { clarification } }] : [],
            result: pending ? { planned_stages: plannedStages } : {}, error: pending ? '' : 'mock 停止',
            created_ms: Date.now() - 45000, finished_ms: Date.now(),
          },
        }),
      })
    }
    return route.continue()
  })

  await p.goto(h.A + '/#/plugins?view=develop&sub=ide')
  await p.waitForSelector('.plugin-ide', { timeout: 25000 })
  await p.waitForSelector('.ide-chat-composer', { timeout: 15000 })
  await p.waitForTimeout(600)
  h.check('插件 IDE 页签可打开', p.url().includes('view=develop') && p.url().includes('sub=ide'), p.url())
  h.check('无只读提示（管理员可写）', (await p.locator('.ide-alert', { hasText: '当前账号没有' }).count()) === 0)

  // ---- 设备编程 Agent 配置：顶部「配置编程 Agent」按钮弹出抽屉，页面无 AI 辅助卡片与目标摘要 ----
  const pipelineCard = p.locator('.ide-task-summary')
  const waitDropdownClosed = () => p.waitForFunction(() => [...document.querySelectorAll('.el-select-dropdown')].every((d) => {
    const rect = d.getBoundingClientRect()
    return rect.width === 0 || rect.height === 0 || getComputedStyle(d).visibility === 'hidden'
  }), null, { timeout: 5000 })
  const configBtn = targetConfigButton(p)
  const pageText = await p.locator('.plugin-ide').innerText()
  h.check('顶部有配置编程 Agent 按钮，普通开发只保留会话输入且无重复人工入口',
    (await configBtn.count()) === 1 && (await p.locator('.ide-ai').count()) === 0 &&
    !pageText.includes('AI 辅助开发') && !pageText.includes('AI 生成完整方案') &&
    !pageText.includes('AI 完善当前草稿') &&
    (await p.locator('.target-row:visible').count()) === 0 &&
    (await p.locator('.target-summary').count()) === 0 &&
    (await pipelineCard.count()) === 0 &&
    (await p.locator('.ide-chat-composer').count()) === 1 &&
    (await p.locator('.pipeline-el-form').count()) === 0,
    pageText.slice(0, 200))
  await configBtn.click()
  const targetDrawer = p.locator('.el-drawer').filter({ hasText: '配置设备编程 Agent' }).first()
  await targetDrawer.waitFor({ state: 'visible', timeout: 8000 })
  h.check('点击按钮弹出配置抽屉', await targetDrawer.isVisible())
  const targetItem = (label) => targetDrawer.locator('.target-item').filter({
    has: p.locator('.el-form-item__label', { hasText: label }),
  }).first()
  const modelItem = targetItem('模型（可选）')
  h.check('模型字段为下拉选择', (await modelItem.locator('.el-select').count()) === 1 &&
    (await modelItem.locator('.el-select__wrapper').count()) === 1)
  // 选设备 → 自动选中默认 codebuddy 并带入其默认模型
  await targetItem('目标设备').locator('.el-select__wrapper').click()
  await p.waitForSelector('.el-select-dropdown:visible .el-select-dropdown__item', { timeout: 5000 })
  const devOpts = await p.locator('.el-select-dropdown:visible .el-select-dropdown__item').allInnerTexts()
  h.check('设备下拉列出 mock 设备与在线状态',
    devOpts.some((t) => t.includes('测试设备') && t.includes('在线')) &&
    devOpts.some((t) => t.includes('备用设备') && t.includes('离线')), devOpts.join('|'))
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: '测试设备' }).first().click()
  await waitDropdownClosed()
  await p.waitForFunction(() => {
    const el = document.querySelector('.el-drawer .target-desc')
    return el && el.innerText.includes('deepseek-v4.1-flash')
  }, null, { timeout: 10000 })
  h.check('加载目标后默认 Agent 与模型带入', targetsWithDev >= 1 &&
    (await targetItem('编程 Agent 类型').innerText()).includes('codebuddy') &&
    (await modelItem.innerText()).includes('deepseek-v4.1-flash'),
    await modelItem.innerText())
  h.check('抽屉内展示 Agent 探测信息',
    (await targetDrawer.locator('.target-desc').innerText()).includes('codebuddy') &&
    (await targetDrawer.locator('.target-desc').innerText()).includes('/usr/local/bin/codebuddy-cli'),
    await targetDrawer.locator('.target-desc').innerText())
  // 打开模型下拉：选项来自后端 models
  await modelItem.locator('.el-select__wrapper').click()
  await p.waitForSelector('.el-select-dropdown:visible .el-select-dropdown__item', { timeout: 5000 })
  const codebuddyOpts = await p.locator('.el-select-dropdown:visible .el-select-dropdown__item').allInnerTexts()
  h.check('模型下拉列出 Agent 可选模型', codebuddyOpts.length === MODEL_OPTS.codebuddy.length &&
    codebuddyOpts.some((t) => t.includes('deepseek-v4.1-flash')) &&
    codebuddyOpts.some((t) => t.includes('glm-5.4')), codebuddyOpts.join('|'))
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: 'glm-5.4' }).first().click()
  await waitDropdownClosed()
  await p.waitForTimeout(200)
  h.check('可下拉选择模型', (await modelItem.innerText()).includes('glm-5.4'), await modelItem.innerText())
  const modeItem = targetItem('工作模式')
  const permItem = targetItem('编程权限')
  h.check('抽屉同时提供工作模式与编程权限下拉', (await modeItem.locator('.el-select').count()) === 1 &&
    (await permItem.locator('.el-select').count()) === 1)
  const chooseMode = async (item, value) => {
    await item.locator('.el-select__wrapper').click()
    const opts = p.locator('.el-select-dropdown:visible .el-select-dropdown__item')
    await opts.filter({ hasText: value }).first().click()
    await waitDropdownClosed()
  }
  await chooseMode(modeItem, 'ptc')
  await chooseMode(permItem, 'acceptEdits')
  h.check('工作模式与权限分别可选', (await modeItem.innerText()).includes('ptc') &&
    (await permItem.innerText()).includes('acceptEdits'),
    { mode: await modeItem.innerText(), permission: await permItem.innerText() })
  await h.shot(p, 'plugin-ide-permission-desktop')
  // 切换 Agent 类型 → 模型重置为新 Agent 默认模型，下拉切换为新清单
  await targetItem('编程 Agent 类型').locator('.el-select__wrapper').click()
  await p.waitForSelector('.el-select-dropdown:visible .el-select-dropdown__item', { timeout: 5000 })
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: 'kimi' }).first().click()
  await waitDropdownClosed()
  await p.waitForTimeout(300)
  h.check('切换 Agent 后模型重置为该 Agent 默认模型',
    (await modelItem.innerText()).includes('Kimi K3.1 Pro'), await modelItem.innerText())
  await modelItem.locator('.el-select__wrapper').click()
  await p.waitForSelector('.el-select-dropdown:visible .el-select-dropdown__item', { timeout: 5000 })
  const kimiOpts = await p.locator('.el-select-dropdown:visible .el-select-dropdown__item').allInnerTexts()
  h.check('切换 Agent 后模型下拉切换为新清单', kimiOpts.length === MODEL_OPTS.kimi.length &&
    kimiOpts.some((t) => t.includes('DeepSeek V4.1 Flash')), kimiOpts.join('|'))
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: 'DeepSeek V4.1 Flash' }).first().click()
  await waitDropdownClosed()
  await p.waitForTimeout(200)
  h.check('kimi 下拉选择生效', (await modelItem.innerText()).includes('DeepSeek V4.1 Flash'),
    await modelItem.innerText())
  h.check('切换 Agent 后清除旧权限模式', !(await targetItem('编程权限').innerText()).includes('acceptEdits'))
  h.check('kimi 无工作模式字段', (await targetItem('工作模式').count()) === 0)
  await chooseMode(targetItem('编程权限'), 'auto')
  // 关闭抽屉后页面恢复紧凑布局；普通开发不再显示第二套人工需求表单
  await targetDrawer.locator('.target-drawer-foot button', { hasText: '完成' }).click()
  await targetDrawer.waitFor({ state: 'hidden', timeout: 6000 })
  await p.waitForTimeout(250)
  {
    const rowVis = await p.locator('.target-row:visible').count()
    const btnVis = await configBtn.isVisible()
    const pipelineCount = await pipelineCard.count()
    const formCount = await p.locator('.pipeline-el-form').count()
    h.check('关闭抽屉后无内联配置表单，普通开发只剩会话输入',
      rowVis === 0 && btnVis && pipelineCount === 0 && formCount === 0 &&
      (await p.locator('.ide-chat-composer').count()) === 1,
      { rowVis, btnVis, pipelineCount, formCount })
  }
  await p.waitForTimeout(400)
  h.check('目标配置保存到当前账号（PUT /plugin-ide/target）',
    targetPuts.length > 0 && savedTarget.devid === 'dev1' && savedTarget.agent === 'kimi' &&
    savedTarget.model === 'deepseek/deepseek-flash' && savedTarget.mode === '' &&
    savedTarget.permission_mode === 'auto', { savedTarget, puts: targetPuts.length })
  // 刷新页面后自动恢复上次保存的目标配置（账号数据库持久化）
  await p.reload()
  await p.waitForSelector('.plugin-ide', { timeout: 25000 })
  await p.waitForSelector('.ide-chat-composer', { timeout: 15000 })
  await p.waitForTimeout(800)
  await targetConfigButton(p).click()
  const reloadDrawer = p.locator('.el-drawer').filter({ hasText: '配置设备编程 Agent' }).first()
  await reloadDrawer.waitFor({ state: 'visible', timeout: 8000 })
  await p.waitForTimeout(500)
  const savedTargetItem = (label) => reloadDrawer.locator('.target-item').filter({
    has: p.locator('.el-form-item__label', { hasText: label }),
  }).first()
  const restoredText = [
    await savedTargetItem('目标设备').innerText(),
    await savedTargetItem('编程 Agent 类型').innerText(),
    await savedTargetItem('模型（可选）').innerText(),
    await savedTargetItem('编程权限').innerText(),
  ].join(' / ')
  const restoredModeCount = await reloadDrawer.locator('.target-item').filter({
    has: p.locator('.el-form-item__label', { hasText: '工作模式' }),
  }).count()
  h.check('刷新后自动恢复上次保存的目标设备/Agent/模型/权限（kimi 无工作模式）',
    restoredText.includes('测试设备') && restoredText.includes('kimi') &&
    restoredText.includes('DeepSeek V4.1 Flash') && restoredText.includes('auto') &&
    restoredModeCount === 0, { restoredText, restoredModeCount })
  await reloadDrawer.locator('.target-drawer-foot button', { hasText: '完成' }).click()
  await reloadDrawer.waitFor({ state: 'hidden', timeout: 6000 })
  // 保存的设备不在当前账号可见列表时自动清空
  savedTarget = { devid: 'ghost-dev', agent: 'kimi', model: 'ghost-model', mode: 'ptc', permission_mode: 'auto' }
  await p.reload()
  await p.waitForSelector('.ide-chat-composer', { timeout: 15000 })
  await p.waitForTimeout(1500)
  h.check('失效/无权限设备自动清空账号保存配置',
    savedTarget.devid === '' && savedTarget.agent === '' && savedTarget.model === '' &&
    savedTarget.mode === '' && savedTarget.permission_mode === '',
    savedTarget)
  await p.reload()
  await p.waitForSelector('.ide-chat-composer', { timeout: 15000 })
  await p.waitForTimeout(500)

  // ---- 会话优先：输入框直接创建项目、保存消息、粘贴多图并启动流水线 ----
  const targetBtn = targetConfigButton(p)
  await targetBtn.click()
  const pipeDrawer = p.locator('.el-drawer').filter({ hasText: '配置设备编程 Agent' }).first()
  await pipeDrawer.waitFor({ state: 'visible', timeout: 8000 })
  await pipeDrawer.locator('.target-item').filter({ has: p.locator('.el-form-item__label', { hasText: '目标设备' }) }).first().locator('.el-select__wrapper').click()
  await p.waitForSelector('.el-select-dropdown:visible .el-select-dropdown__item', { timeout: 5000 })
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: '测试设备' }).first().click()
  await waitDropdownClosed()
  await pipeDrawer.locator('.target-drawer-foot button', { hasText: '完成' }).click()
  await pipeDrawer.waitFor({ state: 'hidden', timeout: 6000 })
  const intent = '通过会话实现一个日志查看插件'
  const composer = p.locator('.ide-chat-composer')
  const chatInput = composer.locator('textarea')
  await chatInput.fill(intent)
  await chatInput.focus()
  const chatScreens = await p.evaluate(() => ['#327bfa', '#168052'].map(color => {
    const canvas = document.createElement('canvas')
    canvas.width = 100
    canvas.height = 60
    const ctx = canvas.getContext('2d')
    ctx.fillStyle = color
    ctx.fillRect(0, 0, 100, 60)
    return canvas.toDataURL('image/png')
  }))
  for (const url of [...chatScreens, chatScreens[0]]) await pasteScreenshot(p, url)
  await composer.getByAltText('待发送截图 2').waitFor()
  h.check('会话粘贴两张不同截图且保留输入文字', (await chatInput.inputValue()) === intent)
  const projectResp = p.waitForResponse(r => r.url().endsWith('/api/v1/plugin-ide/projects') && r.request().method() === 'POST')
  const messageResp = p.waitForResponse(r => r.url().includes('/plugin-ide/projects/') && r.url().endsWith('/messages') && r.request().method() === 'POST')
  const pipelineResp = p.waitForResponse(r => r.url().includes('/plugin-ide/projects/') && r.url().endsWith('/pipeline') && r.request().method() === 'POST')
  await composer.getByRole('button', { name: '发送并开发' }).click()
  const projectResponse = await projectResp
  const messageResponse = await messageResp
  const pipelineResponse = await pipelineResp
  h.check('会话首轮自动创建项目', projectResponse.status() === 200 && messageResponse.status() === 200 && pipelineResponse.status() === 200)
  h.check('会话发送按钮存在且不回退人工表单',
    await composer.getByRole('button', { name: /发送并开发|提交补充需求/ }).count() === 1 &&
    await p.locator('.pipeline-el-form').count() === 0 &&
    (await p.locator('.ide-task-summary').count()) === 1)
  const message = p.locator('.ide-chat-msg').filter({ hasText: intent })
  await message.getByAltText('会话截图 2', { exact: true }).waitFor()
  const savedMessage = (await messageResponse.json()).data
  h.check('会话只发送两张不同截图，且通过消息 ID 启动开发',
    messageResponse.request().postDataJSON().images.length === 2 &&
    pipelineResponse.request().postDataJSON().conversation_message_id === savedMessage.id &&
    await message.locator('.ide-chat-image').count() === 2)
  for (const img of await message.getByAltText(/^会话截图 [12]$/).all()) await img.evaluate(el => el.decode())
  await shotIde(p, 'workspace-desktop')
  await p.getByRole('button', { name: '任务详情', exact: true }).click()
  const currentTask = p.getByRole('dialog', { name: '开发任务详情' })
  await currentTask.getByText(/#910258/).first().waitFor()
  h.check('任务详情打开时不退出当前会话', await message.count() === 1)
  await currentTask.getByText('待补充需求，后续阶段未执行').waitFor()
  h.check('待确认的任务不显示已完成，发布与部署仍待执行',
    await currentTask.getByText('全部阶段完成', { exact: true }).count() === 0 &&
    await currentTask.getByText('待执行', { exact: true }).count() === 7)
  await p.waitForTimeout(400)
  await shotIde(p, 'task-desktop')
  await currentTask.getByRole('button', { name: /关闭|Close/ }).click()
  await currentTask.waitFor({ state: 'hidden' })
  const reply = composer.getByRole('button', { name: '提交补充需求' })
  await reply.waitFor()
  await p.locator('.ide-chat-msg').getByText(clarification, { exact: true }).waitFor()
  h.check('待补充时显示原编程 Agent 且不提供更改入口',
    await composer.getByText(/原编程 Agent：.*codebuddy/).count() === 1 &&
    await composer.getByRole('button', { name: '更改配置' }).count() === 0)
  await chatInput.fill('只读列出 /var/log/app，最多 10 行。')
  const answerResp = p.waitForResponse(r => r.url() === pipelineResponse.url() && r.request().method() === 'POST')
  await reply.click()
  const answer = await answerResp
  const answerBody = answer.request().postDataJSON()
  h.check('补充需求从同一会话提交并关联暂停任务', answer.status() === 200 &&
    answerBody.confirmation_job_id === 910258 && answerBody.conversation_message_id > savedMessage.id &&
    !("publish" in answerBody) && !("devid" in answerBody))
  await openWorkspaceMenuItem(p, '规范与模板检查')
  const specDrawer = p.locator('.spec-drawer')
  await specDrawer.waitFor({ state: 'visible', timeout: 5000 })
  const specText = await specDrawer.innerText()
  h.check('人工表单放入规范抽屉', specText.includes('人工填表模式仅用于核对') &&
    specText.includes('插件 ID') && specText.includes('检查当前规范'), specText.slice(0, 240))
  const stepsText = await specDrawer.locator('.ide-steps').innerText()
  for (const s of ['宿主与元数据', '需求分析', '功能建模 ops', '界面建模', '生成与下载']) {
    h.check('步骤包含: ' + s, stepsText.includes(s), stepsText)
  }
  h.check('规范抽屉步骤计数 1/5', (await specDrawer.locator('.ide-actions').innerText()).includes('步骤 1 / 5'))
  await shotIde(p, 'spec-desktop')
  await specDrawer.locator('.el-drawer__close-btn').click()
  await specDrawer.waitFor({ state: 'hidden' })
  const focusBtn = p.locator('.ide-conversation .ide-card-head button', { hasText: '放大会话' })
  await focusBtn.click()
  await checkFocusedChat(p, '桌面端')
  await shotIde(p, 'chat-desktop')
  await p.locator('.ide-conversation .ide-card-head button', { hasText: '退出放大' }).click()

  // ---- 三宿主框架 ----
  await openWorkspaceMenuItem(p, '三类宿主框架')
  const hostDrawer = p.locator('.el-drawer').filter({ hasText: '三类宿主框架' }).first()
  await hostDrawer.waitFor({ state: 'visible', timeout: 8000 })
  await p.waitForTimeout(400)
  const tabCount = await hostDrawer.locator('.host-tabs .el-tabs__item').count()
  h.check('宿主框架用 el-tabs 组织三类宿主', tabCount === 3, tabCount)
  const segText = await hostDrawer.locator('.host-tabs .el-tabs__nav').innerText()
  h.check('宿主页签含 Agent/Relay/Client', segText.includes('Agent 插件') && segText.includes('Relay 插件') && segText.includes('Client 插件'), segText)
  h.check('默认选中 Agent 页签', (await hostDrawer.locator('.host-tabs .el-tabs__item.is-active').innerText()).includes('Agent 插件'))
  const hostText = await hostDrawer.locator('.host-tabs .el-tab-pane:visible').innerText()
  for (const k of ['rtunnel/plugins/agent/', 'root_call 支持', 'stream 支持',
    'device.plugin.read（读 op/查看）']) {
    h.check('Agent 宿主页签包含: ' + k, hostText.includes(k), hostText.slice(0, 300))
  }
  h.check('同一时刻只显示当前宿主详情', !hostText.includes('rtunnel/plugins/relay/'), hostText.slice(0, 200))
  await shotIde(p, 'hosts-desktop')

  // 切换宿主页签：Relay 后显示 Relay 详情，再切回 Agent
  await hostDrawer.locator('.host-tabs .el-tabs__item', { hasText: 'Relay 插件' }).click()
  await p.waitForTimeout(500)
  h.check('切换 Relay 页签后高亮 Relay', (await hostDrawer.locator('.host-tabs .el-tabs__item.is-active').innerText()).includes('Relay 插件'))
  const relayText = await hostDrawer.locator('.host-tabs .el-tab-pane:visible').innerText()
  h.check('Relay 页签显示 Relay 宿主详情', relayText.includes('rtunnel/plugins/relay/') && relayText.includes('rtunnel-relay'), relayText.slice(0, 300))
  h.check('Relay 页签标记能力差异', relayText.includes('root_call 不支持') && relayText.includes('stream 不支持'), relayText.slice(0, 400))
  await hostDrawer.locator('.host-tabs .el-tabs__item', { hasText: 'Agent 插件' }).click()
  await p.waitForTimeout(400)
  h.check('切回 Agent 页签', (await hostDrawer.locator('.host-tabs .el-tabs__item.is-active').innerText()).includes('Agent 插件'))
  await hostDrawer.locator('.el-drawer__close-btn').click()
  await hostDrawer.waitFor({ state: 'hidden' })

  // 会话与人工表单使用独立测试项目，避免混入会话项目的快照。
  await chatInput.fill('未发送的修改建议')
  await openWorkspaceMenuItem(p, '新建会话')
  const switchConfirm = p.getByRole('dialog', { name: '切换项目' })
  await switchConfirm.locator('.el-button--primary').click()
  await switchConfirm.waitFor({ state: 'hidden' })
  await p.getByRole('heading', { name: '新会话', exact: true }).waitFor()
  h.check('确认新建会话后清空未发送草稿', (await chatInput.inputValue()) === '')
  const chatProjectId = (await projectResponse.json()).data.id
  const removed = await p.request.delete(h.A + '/api/v1/plugin-ide/projects/' + chatProjectId)
  if (!removed.ok()) throw new Error('未能清理本次临时会话项目')

  const specActions = specDrawer.locator('.ide-actions')
  const openSpec = async () => {
    await openWorkspaceMenuItem(p, '规范与模板检查')
    await specDrawer.waitFor({ state: 'visible' })
  }
  const closeSpec = async () => {
    await specDrawer.locator('.el-drawer__close-btn').click()
    await specDrawer.waitFor({ state: 'hidden' })
  }
  // ---- 备用人工表单：通过规范抽屉进行完整模板校验 ----
  await openWorkspaceMenuItem(p, '规范与模板检查')
  await specDrawer.waitFor({ state: 'visible', timeout: 5000 })
  await p.waitForTimeout(700)

  // ---- 步骤 1：必填校验 ----
  await specActions.getByRole('button', { name: '下一步' }).click()
  await p.waitForTimeout(700)
  const errorCount = await p.locator('.el-form-item__error').count()
  h.check('必填项校验拦截下一步', errorCount >= 3, errorCount)
  h.check('校验失败停留在步骤 1', (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 1 / 5'),
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())

  const itemByLabel = (label) => specDrawer.locator('.ide-form .el-form-item').filter({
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
  await specActions.getByRole('button', { name: '下一步' }).click()
  await p.waitForTimeout(700)
  h.check('metadata 通过进入步骤 2', (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 2 / 5'),
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())

  // ---- 步骤 2：需求分析 ----
  await specDrawer.locator('.ide-section', { hasText: '需求分析' }).waitFor({ timeout: 5000 })
  await specDrawer.locator('.ide-form .el-form-item', { hasText: '需求背景' }).locator('textarea').fill('设备侧需要一个可验证的演示插件')
  await specDrawer.locator('.ide-form .el-form-item', { hasText: '目标' }).first().locator('textarea').fill('读取演示条目并展示概览')
  await specDrawer.locator('.ide-form .el-form-item', { hasText: '使用角色' }).locator('input').fill('设备管理员')
  await specActions.getByRole('button', { name: '下一步' }).click()
  await p.waitForTimeout(500)
  h.check('进入步骤 3 功能建模', (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 3 / 5'),
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())

  // ---- 步骤 3：ops 建模 ----
  h.check('默认有 1 个操作', (await specDrawer.locator('.op-card').count()) === 1, await specDrawer.locator('.op-card').count())
  await specDrawer.locator('button', { hasText: '添加操作' }).click()
  await p.waitForTimeout(300)
  h.check('添加操作后 2 个', (await specDrawer.locator('.op-card').count()) === 2, await specDrawer.locator('.op-card').count())
  await specDrawer.locator('.op-card').nth(1).locator('button', { hasText: '删除' }).first().click()
  await p.waitForTimeout(300)
  h.check('删除操作后回到 1 个', (await specDrawer.locator('.op-card').count()) === 1, await specDrawer.locator('.op-card').count())
  // 给第一个操作添加参数并填写
  await specDrawer.locator('.op-card').first().locator('button', { hasText: '添加参数' }).click()
  await p.waitForTimeout(300)
  const prow = specDrawer.locator('.op-card').first().locator('.sub-row').first()
  await prow.locator('input[placeholder="参数名"]').fill('limit')
  await prow.locator('input[placeholder="参数说明"]').fill('最多返回条数')
  // 再见一个写操作，验证写操作与表单卡片绑定（警告应消失）
  await specDrawer.locator('button', { hasText: '添加操作' }).click()
  await p.waitForTimeout(300)
  const op2 = specDrawer.locator('.op-card').nth(1)
  await op2.locator('input[placeholder^="list_items"]').fill('do_thing')
  await op2.locator('.el-form-item', { hasText: '显示标题' }).locator('input').fill('执行写入')
  await op2.locator('.el-form-item', { hasText: '写操作' }).locator('.el-switch').click()
  await p.waitForTimeout(200)
  await specActions.getByRole('button', { name: '下一步' }).click()
  await p.waitForTimeout(500)
  h.check('进入步骤 4 界面建模', (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 4 / 5'),
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())

  // ---- 步骤 4：界面卡片 ----
  h.check('默认有 1 张卡片', (await specDrawer.locator('.op-card').count()) === 1, await specDrawer.locator('.op-card').count())
  await specDrawer.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  h.check('添加卡片后 2 张', (await specDrawer.locator('.op-card').count()) === 2, await specDrawer.locator('.op-card').count())
  const card2 = specDrawer.locator('.op-card').nth(1)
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
  await specDrawer.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  const card3 = specDrawer.locator('.op-card').nth(2)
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
  await specDrawer.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  const card4 = specDrawer.locator('.op-card').nth(3)
  await choose(cItem(card4, '卡片类型').locator('.el-select'), '文件管理')
  await cItem(card4, '卡片 ID').locator('input').fill('files-fs')
  await cItem(card4, '标题').locator('input').fill('文件管理')
  await cItem(card4, '路径来源字段（path_from_sel）').locator('input').fill('name')
  h.check('文件管理卡片提示复用宿主 FileManagerCard',
    (await card4.innerText()).includes('FileManagerCard'))
  // 控制台卡片：绑定 load/submit 与输出路径
  await specDrawer.locator('button', { hasText: '添加卡片' }).click()
  await p.waitForTimeout(300)
  const card5 = specDrawer.locator('.op-card').nth(4)
  await choose(cItem(card5, '卡片类型').locator('.el-select'), '控制台')
  await cItem(card5, '卡片 ID').locator('input').fill('diag-con')
  await cItem(card5, '标题').locator('input').fill('诊断控制台')
  await choose(cItem(card5, '刷新读取操作（load）').locator('.el-select'), 'list_items')
  await choose(cItem(card5, '执行操作（submit）').locator('.el-select'), 'do_thing')
  await cItem(card5, '结果文本路径（result_path）').locator('input').fill('items')
  await cItem(card5, '结果标题').locator('input').fill('输出')
  await cItem(card5, '空输出文案').locator('input').fill('暂无输出')
  await h.shot(p, 'plugin-ide-step4')
  await specActions.getByRole('button', { name: '下一步' }).click()
  await p.waitForTimeout(500)
  h.check('进入步骤 5 生成与下载', (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 5 / 5'),
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())
  h.check('未保存时显示下载提示', (await p.locator('.ide-download-hint').count()) === 1)

  // ---- 步骤 5：实现源码（载入骨架 / 手写实现覆盖 cpp） ----
  const srcSec = specDrawer.locator('.ide-section', { hasText: '实现源码（可选）' })
  await srcSec.locator('button', { hasText: '载入当前骨架' }).click()
  await p.waitForFunction(() => {
    const ta = document.querySelector('.ide-source-edit textarea')
    return ta && ta.value.includes('rt_plugin_entry')
  }, { timeout: 15000 })
  const skel = await specDrawer.locator('.ide-source-edit textarea').inputValue()
  h.check('载入当前骨架生成 ABI3 源码', skel.includes('rt_plugin_entry') && skel.includes('RT_PLUGIN_INVOKE') &&
    skel.includes('list_items'), skel.slice(0, 120))
  const CUSTOM_SRC = '#include "rt_plugin.h"\nextern "C" int rt_plugin_entry(const rt_plugin_api* a) { (void)a; return 0; }\nRT_PLUGIN_INVOKE(runPlugin, "custom failure")\n'
  await specDrawer.locator('.ide-source-edit textarea').fill(CUSTOM_SRC)
  h.check('实现源码字符计数显示', (await srcSec.innerText()).includes('已填写 ' + CUSTOM_SRC.length + ' 字符'),
    await srcSec.innerText())
  await specDrawer.getByRole('button', { name: '生成预览', exact: true }).click()
  await p.waitForSelector('.preview-desc', { timeout: 15000 })
  await p.waitForTimeout(500)
  const prevText = await specDrawer.innerText()
  h.check('预览摘要含插件 ID', prevText.includes('ui-demo') && prevText.includes('UI 演示插件'), prevText.slice(0, 300))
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
  await specDrawer.locator('.el-drawer__close-btn').click()
  await specDrawer.waitFor({ state: 'hidden', timeout: 6000 })
  await openSpec(); await specActions.getByRole('button', { name: '保存草稿' }).click()
  await p.waitForSelector('.el-message--success:has-text("草稿已保存")', { timeout: 12000 })
  const msg = await p.locator('.el-message', { hasText: '草稿已保存' }).last().innerText()
  h.check('保存草稿成功提示', msg.includes('草稿已保存'), msg)
  await p.waitForTimeout(400)
  h.check('保存后隐藏下载提示', (await p.locator('.ide-download-hint').count()) === 0)

  let dlUrl = ''
  p.context().on('request', (req) => {
    if (/\/api\/v1\/plugin-ide\/projects\/\d+\/download$/.test(req.url())) dlUrl = req.url()
  })
  await specActions.getByRole('button', { name: '下载项目包' }).click()
  await p.waitForTimeout(1200)
  h.check('下载按钮触发项目包请求', /\/download$/.test(dlUrl), dlUrl)

  await closeSpec()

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
  await openSpec()
  const loadedName = await itemByLabel('项目名称（草稿名）').locator('input').inputValue()
  const loadedId = await itemByLabel('插件 ID').locator('input').inputValue()
  h.check('载入项目回填项目名', loadedName === 'UI 端到端演示', loadedName)
  h.check('载入项目回填插件 ID', loadedId === 'ui-demo', loadedId)
  await specDrawer.locator('.ide-steps .step-link', { hasText: '界面建模' }).click()
  await p.waitForTimeout(500)
  const loadedTbl = specDrawer.locator('.op-card').nth(2)
  h.check('载入项目回填表格行选择/列配置',
    (await loadedTbl.locator('.el-form-item', { hasText: '行唯一键（select_key）' }).locator('input').inputValue()) === 'name' &&
    (await loadedTbl.locator('.col-num').nth(1).locator('input').inputValue()) === '160',
    await loadedTbl.innerText().then((x) => x.slice(0, 200)))
  const loadedFs = specDrawer.locator('.op-card').nth(3)
  h.check('载入项目回填 fs 卡片',
    (await loadedFs.locator('.el-form-item', { hasText: '路径来源字段（path_from_sel）' }).locator('input').inputValue()) === 'name')
  await specDrawer.locator('.ide-steps .step-link', { hasText: '生成与下载' }).click()
  await p.waitForTimeout(500)
  h.check('载入项目回填实现源码', (await specDrawer.locator('.ide-source-edit textarea').inputValue()) === CUSTOM_SRC)
  // ---- 开发历史：编辑自动记录、保存/下载/分析/更新事件、详情 diff ----
  const histPosts = []
  p.context().on('request', (req) => {
    if (req.method() === 'POST' && /\/api\/v1\/plugin-ide\/projects\/\d+\/events$/.test(req.url())) {
      try { histPosts.push(req.postDataJSON()) } catch (e) { histPosts.push({}) }
    }
  })
  await specDrawer.locator('.ide-steps .step-link', { hasText: '宿主与元数据' }).click()
  await p.waitForTimeout(400)
  await itemByLabel('插件描述').locator('textarea').fill('历史编辑描述')
  await p.waitForTimeout(1900)
  const editEv = histPosts.some((b) => (b.items || [b]).some((x) => x.kind === 'ui.edit' &&
    x.spec && x.spec.plugin && x.spec.plugin.description === '历史编辑描述'))
  h.check('表单编辑自动记录 ui.edit 事件（含快照）', editEv, JSON.stringify(histPosts).slice(0, 240))
  await specDrawer.locator('.ide-steps .step-link', { hasText: '生成与下载' }).click()
  await p.waitForTimeout(500)
  const analyzeResp = p.waitForResponse((r) => r.url().includes('/api/v1/plugin-ide/analyze') && r.request().method() === 'POST' && r.status() === 200, { timeout: 15000 })
  await specDrawer.getByRole('button', { name: '生成预览', exact: true }).click()
  await analyzeResp
  await p.waitForTimeout(800)
  const anEv = histPosts.some((b) => (b.items || [b]).some((x) => x.kind === 'project.analyze'))
  h.check('生成预览记录 project.analyze 事件', anEv, JSON.stringify(histPosts).slice(0, 240))
  await closeSpec()
  await openSpec(); await specActions.getByRole('button', { name: '保存草稿' }).click()
  await p.waitForTimeout(1200)
  await closeSpec()
  const histBtn = p.locator('.ide-conversation-head button', { hasText: '开发历史' })
  h.check('工具栏开发历史按钮显示计数', (await histBtn.innerText()).includes('开发历史 ('), await histBtn.innerText())
  await histBtn.click()
  await p.waitForSelector('.hist-wrap .hist-table .el-table__row', { timeout: 10000 })
  await p.waitForTimeout(700)
  const histRows = p.locator('.hist-table .el-table__row')
  const histTexts = await histRows.allInnerTexts()
  const histJoined = histTexts.join(' | ')
  h.check('历史列表含创建/下载/编辑/分析/保存事件',
    histTexts.length >= 5 && histJoined.includes('创建项目与初始方案') && histJoined.includes('下载项目包') &&
    histJoined.includes('编辑表单') && histJoined.includes('生成预览') && histJoined.includes('保存草稿'),
    histJoined.slice(0, 400))
  h.check('历史抽屉带分页与摘要', (await p.locator('.hist-wrap .list-pager .el-pagination').count()) === 1 &&
    (await p.locator('.hist-summary').innerText()).includes('事件 / 快照'),
    await p.locator('.hist-summary').innerText())
  const editRow = p.locator('.hist-table .el-table__row', { hasText: '编辑表单' }).first()
  await editRow.click()
  await p.waitForSelector('.hist-detail', { timeout: 8000 })
  await p.waitForTimeout(500)
  const diffText = await p.locator('.hist-detail .hist-diff-list').innerText()
  h.check('历史详情展示字段 diff 与前后值',
    diffText.includes('plugin.description') && diffText.includes('由 UI 用例创建的演示插件') &&
    diffText.includes('历史编辑描述'), diffText.slice(0, 260))
  await h.shot(p, 'plugin-ide-history')

  // ---- 回放：抽屉控制、横幅、步骤切换、关闭抽屉继续回放、暂停/播放 ----
  await p.locator('.hist-replay-bar button', { hasText: '从头回放' }).click()
  await p.waitForSelector('.ide-replay-banner', { timeout: 10000 })
  await p.locator('.hist-replay-bar button', { hasText: '暂停' }).click()
  await p.waitForTimeout(400)
  let bannerText = await p.locator('.ide-replay-banner').innerText()
  h.check('从头回放从第 1 步开始并进入只读回放态',
    /第 1 \/ \d+ 步/.test(bannerText) && (await p.locator('.plugin-ide.replaying').count()) === 1,
    (bannerText.slice(0, 160), await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()))
  h.check('回放初始步骤与表单跟随创建快照',
    (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 1 / 5') &&
    (await itemByLabel('插件描述').locator('textarea').inputValue()) === '由 UI 用例创建的演示插件',
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())
  await p.locator('.hist-replay-bar button', { hasText: '下一步' }).click()
  await p.waitForTimeout(500)
  bannerText = await p.locator('.ide-replay-banner').innerText()
  h.check('回放到下载事件跳到第 5 步', /第 2 \/ \d+ 步/.test(bannerText) &&
    (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 5 / 5'),
    (bannerText.slice(0, 120), await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()))
  await p.locator('.hist-replay-bar button', { hasText: '上一步' }).click()
  await p.waitForTimeout(500)
  h.check('回放上一步回到第 1 步', (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 1 / 5'),
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())
  await p.keyboard.press('Escape')
  await p.waitForSelector('.hist-wrap', { state: 'hidden', timeout: 6000 })
  h.check('关闭历史抽屉保留回放横幅', (await p.locator('.ide-replay-banner').count()) === 1 &&
    (await p.locator('.plugin-ide.replaying').count()) === 1)
  await p.locator('.ide-replay-banner button', { hasText: '下一步' }).click()
  await p.waitForTimeout(500)
  await p.locator('.ide-replay-banner button', { hasText: '下一步' }).click()
  await p.waitForTimeout(500)
  bannerText = await p.locator('.ide-replay-banner').innerText()
  h.check('横幅下一步回放到编辑事件并回填表单',
    /第 3 \/ \d+ 步/.test(bannerText) && (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 1 / 5') &&
    (await itemByLabel('插件描述').locator('textarea').inputValue()) === '历史编辑描述',
    (bannerText.slice(0, 160), await itemByLabel('插件描述').locator('textarea').inputValue()))
  await h.shot(p, 'plugin-ide-replay')
  await p.locator('.ide-replay-banner button', { hasText: '播放' }).click()
  await p.waitForTimeout(250)
  const playingNow = await p.locator('.ide-replay-banner button', { hasText: '暂停' }).count()
  await p.locator('.ide-replay-banner button', { hasText: '暂停' }).click()
  await p.waitForTimeout(250)
  const pausedText = await p.locator('.ide-replay-banner').innerText()
  await p.waitForTimeout(1600)
  const stillText = await p.locator('.ide-replay-banner').innerText()
  h.check('回放播放/暂停并停在当前步', playingNow === 1 && pausedText === stillText, (playingNow, pausedText.slice(0, 80)))
  await p.locator('.ide-replay-banner button', { hasText: '退出回放' }).click()
  await p.waitForTimeout(400)
  h.check('退出回放恢复可编辑态', (await p.locator('.ide-replay-banner').count()) === 0 &&
    (await p.locator('.plugin-ide.replaying').count()) === 0)

  // ---- 载入任意一步到表单：无快照事件回退最近前置快照 ----
  await p.locator('.ide-conversation-head button', { hasText: '开发历史' }).click()
  await p.waitForSelector('.hist-wrap .hist-table .el-table__row', { timeout: 10000 })
  await p.waitForTimeout(600)
  await p.locator('.hist-table .el-table__row', { hasText: '下载项目包' }).first().click()
  await p.waitForSelector('.hist-detail', { timeout: 8000 })
  await p.waitForTimeout(500)
  const dlDetail = await p.locator('.hist-detail').innerText()
  h.check('无快照事件详情回退前置快照',
    dlDetail.includes('第 1 步快照') && dlDetail.includes('ui-demo-plugin-ide-0.1.0.tar.gz'),
    dlDetail.slice(0, 260))
  await p.locator('.hist-detail-actions button', { hasText: '载入此步到表单' }).click()
  await p.waitForSelector('.el-message--success:has-text("已载入第 2 步方案到表单")', { timeout: 8000 })
  await p.keyboard.press('Escape')
  await p.waitForSelector('.hist-wrap', { state: 'hidden', timeout: 6000 })
  await openSpec()
  h.check('载入此步恢复对应步骤', (await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText()).includes('步骤 5 / 5'),
    await p.locator('.ide-actions').filter({ hasText: /步骤/ }).last().innerText())
  await specDrawer.locator('.ide-steps .step-link', { hasText: '宿主与元数据' }).click()
  await p.waitForTimeout(400)
  h.check('载入此步恢复前置快照内容',
    (await itemByLabel('插件描述').locator('textarea').inputValue()) === '由 UI 用例创建的演示插件',
    await itemByLabel('插件描述').locator('textarea').inputValue())
  await closeSpec()
  await p.locator('.ide-top-actions button', { hasText: '我的项目' }).click()
  await p.waitForSelector('.el-drawer .proj-table .el-table__row', { timeout: 10000 })
  await p.locator('.el-drawer .proj-table .el-table__row').first().getByRole('button', { name: '载入', exact: true }).click()
  const reloadCurrentConfirm = p.getByRole('dialog', { name: '切换项目' })
  if (await reloadCurrentConfirm.count()) await reloadCurrentConfirm.locator('.el-button--primary').click()
  await p.waitForSelector('.el-drawer .proj-table', { state: 'hidden', timeout: 10000 })
  // 续开发也从同一个会话输入框发起，不再依赖主页面第二套 pipeline 表单
  const reviseComposer = p.locator('.ide-chat-composer')
  const reviseInput = reviseComposer.locator('textarea')
  await reviseInput.fill('')
  h.check('会话输入为空时不能启动续开发', await reviseComposer.getByRole('button', { name: '发送并开发' }).isDisabled())
  await reviseInput.fill('调整既有源码的返回字段')
  const revisionRequests = []
  const trackRevision = r => revisionRequests.push(r)
  p.on('request', trackRevision)
  await Promise.all([
    p.waitForResponse(r => r.url().includes('/plugin-ide/projects/') && r.url().endsWith('/pipeline') && r.request().method() === 'POST'),
    reviseComposer.getByRole('button', { name: '发送并开发' }).click(),
  ])
  p.off('request', trackRevision)
  const revisionBody = pipelineStarts.at(-1).body
  h.check('会话续开发以已保存项目提交且不发布或部署', revisionBody.revise === true &&
    revisionBody.intent === '调整既有源码的返回字段' && revisionBody.publish === undefined && revisionBody.deploy === undefined, revisionBody)
  const oldProjectPath = new URL(pipelineStarts.at(-1).url).pathname.slice(0, -'/pipeline'.length)
  const newIntent = '新建一个 relay 插件管理 sqlite 数据库'
  await reviseInput.fill(newIntent)
  await reviseInput.focus()
  for (const url of [...chatScreens, chatScreens[0]]) await pasteScreenshot(p, url)
  await reviseComposer.getByAltText('待发送截图 2').waitFor()
  const newProject = p.waitForResponse(r => r.url().endsWith('/api/v1/plugin-ide/projects') && r.request().method() === 'POST')
  const newMessage = p.waitForResponse(r => r.url().endsWith('/messages') && r.request().method() === 'POST')
  const newPipeline = p.waitForResponse(r => r.url().endsWith('/pipeline') && r.request().method() === 'POST')
  await reviseComposer.getByRole('button', { name: '发送并开发' }).click()
  await p.getByRole('button', { name: '新建并继续' }).click()
  const [created, saved, started] = await Promise.all([newProject, newMessage, newPipeline])
  const newProjectId = (await created.json()).data.id
  const newProjectPath = '/api/v1/plugin-ide/projects/' + newProjectId
  const body = started.request().postDataJSON()
  const messageBody = saved.request().postDataJSON()
  h.check('新插件需求确认后切换到 Relay 项目并自动发布部署', newProjectPath !== oldProjectPath &&
    created.request().postDataJSON().spec.kind === 'relay' && new URL(started.url()).pathname === newProjectPath + '/pipeline' &&
    body.kind_hint === 'relay' && body.revise === false && body.publish === true && body.deploy === true, body)
  const imageColors = await p.evaluate(async images => {
    const canvas = document.createElement('canvas')
    canvas.width = canvas.height = 1
    const ctx = canvas.getContext('2d')
    return Promise.all(images.map(async x => {
      const img = new Image()
      img.src = 'data:' + x.image_mime + ';base64,' + x.image_base64
      await img.decode()
      ctx.drawImage(img, 0, 0, 1, 1)
      return Array.from(ctx.getImageData(0, 0, 1, 1).data).join(',')
    }))
  }, messageBody.images)
  h.check('新需求与去重截图仅写入新项目并绑定本轮作业', saved.ok() && new URL(saved.url()).pathname === newProjectPath + '/messages' &&
    body.conversation_message_id === (await saved.json()).data.id && messageBody.text === newIntent &&
    imageColors.join(';') === '50,123,250,255;22,128,82,255', imageColors)
  h.check('会话续开发不通过编辑表单重写已保存项目', !revisionRequests.some(r =>
    r.method() === 'PATCH' && r.url().includes('/plugin-ide/projects/')))

  // 删除新项目后仍须保留旧项目。
  await p.locator('.ide-top-actions button', { hasText: '我的项目' }).click()
  const newRow = p.locator('.el-drawer .proj-table .el-table__row').filter({ hasText: created.request().postDataJSON().project_name })
  await newRow.getByRole('button', { name: '项目更多操作' }).click()
  await p.getByRole('menuitem', { name: '删除项目', exact: true }).click()
  await p.waitForSelector('.el-message-box', { timeout: 8000 })
  await p.locator('.el-message-box__btns .el-button--primary').click()
  await newRow.waitFor({ state: 'hidden' })
  h.check('删除新草稿后旧项目仍保留', (await p.request.get(h.A + oldProjectPath)).ok())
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
  await openSpec()
  await specDrawer.locator('.ide-steps .step-link', { hasText: '界面建模' }).click()
  await p.waitForTimeout(400)
  h.check('多页签卡片扁平合并到表单', (await specDrawer.locator('.op-card').count()) === 2,
    await specDrawer.locator('.op-card').count())
  await p.setViewportSize({ width: 390, height: 844 })
  await p.waitForTimeout(500)
  const mStep = await p.evaluate(() => ({ sw: document.documentElement.scrollWidth, iw: window.innerWidth }))
  h.check('手机端卡片表单无横向溢出', mStep.sw <= mStep.iw + 1, mStep)
  await h.shot(p, 'plugin-ide-mobile-step4')
  await closeSpec()
  const multiTabWarning = p.locator('.el-message', { hasText: '当前表单只编辑单页签' })
  await multiTabWarning.first().waitFor({ state: 'hidden' })
  await p.locator('.ide-conversation-head button', { hasText: '开发历史' }).click()
  await p.locator('.hist-replay-bar button', { hasText: '从头回放' }).click()
  await p.waitForFunction(() => /第 1 \/ \d+ 步/.test(document.querySelector('.ide-replay-banner')?.textContent || ''))
  h.check('多页签历史进入只读回放不再弹编辑提示', (await multiTabWarning.count()) === 0)
  await p.locator('.el-drawer:visible').filter({ has: p.locator('.hist-wrap') }).locator('.el-drawer__close-btn').click()
  await p.locator('.ide-replay-banner button', { hasText: '退出回放' }).click()

  h.check('桌面端无 JS 错误', errs.length === 0, errs)

  // ---- 手机视口不横向溢出 ----
  const { page: m, errs: merrs, ctx: mctx } = await h.openPage(b, { viewport: { width: 390, height: 844 } })
  await mctx.grantPermissions(['clipboard-read', 'clipboard-write']).catch(() => {})
  await h.login(m)
  await m.goto(h.A + '/#/plugins?view=develop&sub=ide')
  await m.waitForSelector('.ide-chat-composer', { timeout: 20000 })
  await m.waitForTimeout(600)
  await shotIde(m, 'workspace-mobile')
  await m.locator('.ide-conversation').getByRole('button', { name: '放大会话' }).click()
  await checkFocusedChat(m, '手机端')
  await shotIde(m, 'chat-mobile')
  await m.getByRole('button', { name: '退出放大' }).click()
  await openWorkspaceMenuItem(m, '规范与模板检查')
  const mobileSpec = m.locator('.spec-drawer')
  await mobileSpec.getByRole('button', { name: '下一步' }).waitFor()
  await m.waitForTimeout(400)
  await shotIde(m, 'spec-mobile')
  await mobileSpec.locator('.el-drawer__close-btn').click()
  await mobileSpec.waitFor({ state: 'hidden' })
  await openWorkspaceMenuItem(m, '三类宿主框架')
  const mobileHostDrawer = m.locator('.el-drawer').filter({ hasText: '三类宿主框架' }).first()
  await mobileHostDrawer.waitFor({ state: 'visible', timeout: 8000 })
  await m.waitForTimeout(400)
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
  const topM = await m.evaluate(() => {
    const btn = document.querySelector('.ide-chat-composer .ide-target-summary button')
    const pipe = document.querySelector('.ide-task-summary')
    return {
      topBtn: !!btn,
      aiCard: !!document.querySelector('.ide-ai'),
      pipeline: !!pipe,
      duplicateForm: !!document.querySelector('.pipeline-el-form'),
      overflow: !pipe || pipe.scrollWidth <= pipe.clientWidth + 1,
      sw: document.documentElement.scrollWidth, iw: window.innerWidth,
    }
  })
  h.check('手机端顶部有配置编程 Agent 按钮、无 AI 卡片且没有重复人工开发卡片',
    topM.topBtn && !topM.aiCard && !topM.pipeline && !topM.duplicateForm && topM.sw <= topM.iw + 1, topM)
  h.check('手机端宿主详情单列（每行标签+值）', mw.rowCells === 2, mw)
  await shotIde(m, 'hosts-mobile')
  await mobileHostDrawer.locator('.el-drawer__close-btn').click()
  await mobileHostDrawer.waitFor({ state: 'hidden' })
  // 手机端：编程 Agent 配置抽屉（按钮弹出、单列、无横向溢出）
  await targetConfigButton(m).click()
  const mtDrawer = m.locator('.el-drawer').filter({ hasText: '配置设备编程 Agent' }).first()
  await mtDrawer.waitFor({ state: 'visible', timeout: 8000 })
  await m.waitForTimeout(300)
  const mt = await m.evaluate(() => {
    const d = [...document.querySelectorAll('.el-drawer')].find((x) => x.innerText.includes('配置设备编程 Agent'))
    const row = d && d.querySelector('.target-row')
    return {
      drawer: !!d, sw: document.documentElement.scrollWidth, iw: window.innerWidth,
      modelSelect: !!(d && d.querySelector('.target-item .el-select')),
      permission: !!d && d.innerText.includes('编程权限'),
      noLegacyLabel: !!d && !d.innerText.includes('模式（权限）'),
      cols: row ? getComputedStyle(row).gridTemplateColumns.split(' ').length : 0,
    }
  })
  h.check('手机端编程 Agent 配置抽屉打开且单列不溢出',
    mt.drawer && mt.modelSelect && mt.permission && mt.noLegacyLabel &&
    mt.cols === 1 && mt.sw <= mt.iw + 1, mt)
  await h.shot(m, 'plugin-ide-permission-mobile')
  await mtDrawer.locator('.target-drawer-foot button', { hasText: '完成' }).click()
  await m.waitForTimeout(400)
  h.check('手机端无 JS 错误', merrs.length === 0, merrs)

  // ---- 手机端：项目行历史入口、历史抽屉与详情无横向溢出 ----
  const mpr = await m.request.post(h.A + '/api/v1/plugin-ide/projects', {
    data: { project_name: '手机历史', spec: AI_SPEC },
  })
  h.check('手机接口创建历史项目', mpr.status() === 200, mpr.status())
  const mobileProject = (await mpr.json()).data.id
  const modeEvent = await m.request.post(h.A + '/api/v1/plugin-ide/projects/' + mobileProject + '/events', {
    data: { kind: 'pipeline.start', title: '排队智能开发流水线', detail: { permission_mode: 'workspace-write' } },
  })
  h.check('回放测试事件已写入', modeEvent.ok(), modeEvent.status())
  await m.locator('.ide-top-actions button', { hasText: '我的项目' }).click()
  await m.waitForSelector('.el-drawer .proj-table', { timeout: 10000 })
  await m.waitForTimeout(500)
  const mobileHistoryRow = m.locator('.el-drawer .proj-table .el-table__row', { hasText: '手机历史' }).first()
  await mobileHistoryRow.getByRole('button', { name: '项目更多操作' }).click()
  await m.getByRole('menuitem', { name: '开发历史', exact: true }).click()
  await m.waitForSelector('.hist-wrap', { timeout: 10000 })
  await m.waitForTimeout(800)
  const mh = await m.evaluate(() => ({
    sw: document.documentElement.scrollWidth, iw: window.innerWidth,
    rows: document.querySelectorAll('.hist-table .el-table__row').length,
    cols: document.querySelectorAll('.hist-table .el-table__header-wrapper th').length,
    replayBar: !!document.querySelector('.hist-replay-bar'),
  }))
  h.check('手机端项目行历史进入回放抽屉', mh.rows >= 1 && mh.replayBar && mh.sw <= mh.iw + 1, mh)
  h.check('手机端历史表格精简列', mh.cols === 2, mh.cols)
  await m.locator('.hist-table .el-table__row').first().click()
  await m.waitForSelector('.hist-detail', { timeout: 8000 })
  await m.waitForTimeout(500)
  const mhd = await m.evaluate(() => ({
    sw: document.documentElement.scrollWidth, iw: window.innerWidth,
    detail: !!document.querySelector('.hist-detail'),
  }))
  h.check('手机端历史详情无横向溢出', mhd.detail && mhd.sw <= mhd.iw + 1, mhd)
  const browserReplay = m.locator('.hist-detail')
  await browserReplay.getByRole('button', { name: '从这一步回放' }).click()
  await browserReplay.getByText('workspace-write', { exact: true }).waitFor()
  h.check('回放事件详情显示提交时的权限模式', await browserReplay.getByText('编程权限', { exact: true }).isVisible())
  await h.shot(m, 'plugin-ide-mobile-history')
  // 两个任务的列表、筛选、进度恢复与确认取消；设备链路由后端 E2E 覆盖。
  const mockJobs = ['dev1', 'dev2'].map((devid, i) => ({
    id: 924010 + i, project_id: 400 + i, status: 'running', title: '异步开发 ' + devid,
    device_id: devid, stage: 'develop', target: { devid, agent: 'codebuddy' },
    progress: { stage_count: 6, phase: 'running', device_job_id: 'cg-' + i, elapsed_ms: 121000, output_bytes: 2048 },
    created_ms: Date.now() - 127000, updated_ms: Date.now(), heartbeat_ms: Date.now(),
    stages: [{ name: 'generate', status: 'succeeded' }, { name: 'develop', status: 'running', started_ms: Date.now() - 121000 }],
  }))
  for (const [page, size] of [[p, 'desktop'], [m, 'mobile']]) {
    await page.setViewportSize(size === 'desktop' ? { width: 1440, height: 1000 } : { width: 390, height: 844 })
    await page.route('**/api/v1/plugin-ide/pipeline?**', route => {
      const qs = new URL(route.request().url()).searchParams
      const items = mockJobs.filter(j => !qs.get('status') || j.status === qs.get('status'))
      return route.fulfill({ json: { ok: true, data: { items, total: items.length } } })
    })
    await page.route(/\/api\/v1\/plugin-ide\/pipeline\/92401[01](?:\/cancel)?$/, route => {
      const job = mockJobs.find(j => route.request().url().includes(String(j.id)))
      if (route.request().method() === 'POST') {
        job.status = 'cancelled'
        job.error = '设备任务已取消'
        job.cancel_requested = true
      }
      return route.fulfill({ json: { ok: true, data: job } })
    })
    await page.reload()
    const open = page.getByRole('button', { name: '开发任务', exact: true })
    await open.click()
    const drawer = page.getByRole('dialog', { name: '智能开发任务' })
    await drawer.getByText('异步开发 dev2', { exact: false }).waitFor()
    await page.waitForFunction(() => {
      const drawer = document.querySelector('.el-drawer[aria-label="智能开发任务"]')
      return drawer && Math.abs(drawer.getBoundingClientRect().right - innerWidth) < 2
    }, null, { timeout: 5000 })
    h.check(size + ' 任务列表跨项目显示两台设备', await drawer.getByRole('button', { name: '查看' }).count() === 2)
    await h.shot(page, 'plugin-ide-async-' + size + '-list')
    await drawer.getByRole('row', { name: /924011/ }).getByRole('button', { name: '查看' }).click()
    const detail = page.locator('.pipeline-job')
    await detail.getByText(/#924011/).waitFor()
    await detail.getByText('调度心跳').waitFor()
    h.check(size + ' 显示所选任务的进度和设备状态', (await detail.innerText()).includes('121 秒') &&
      (await detail.innerText()).includes('2.0 KB'))
    await page.reload()
    await detail.getByText(/#924011/).waitFor({ timeout: 15000 })
    h.check(size + ' 刷新恢复所选任务', (await detail.innerText()).includes('设备执行'))
    await detail.scrollIntoViewIfNeeded()
    await h.shot(page, 'plugin-ide-async-' + size + '-detail')
    if (size === 'mobile') {
      await page.getByRole('button', { name: '取消任务', exact: true }).click()
      await page.locator('.el-message-box .el-button--primary').click()
      await detail.getByText('设备任务已取消', { exact: true }).waitFor()
      h.check('任务取消后显示最终状态', (await detail.innerText()).includes('已取消'))
    }
  }
  // 评论、关联项目和确认表单在真实前端渲染；设备会话及发布制品另由 API E2E 验证。
  const feedbackProject = { ...AI_SPEC, source: CUSTOM_SRC }
  const createdResp = await p.request.post(h.A + '/api/v1/plugin-ide/projects', {
    data: { project_name: '日志查看器原开发项目', spec: feedbackProject },
  })
  const feedbackProjectId = (await createdResp.json()).data.id
  const feedbackApi = '/api/v1/plugins/agent/ai-log-viewer'
  const screenshot = await p.evaluate(() => {
    const canvas = document.createElement('canvas')
    canvas.width = 400
    canvas.height = 180
    const ctx = canvas.getContext('2d')
    ctx.fillStyle = '#f2f5fa'
    ctx.fillRect(0, 0, 400, 180)
    ctx.fillStyle = '#27496d'
    ctx.fillRect(0, 0, 400, 38)
    ctx.fillStyle = '#fff'
    ctx.font = 'bold 17px sans-serif'
    ctx.fillText('Log viewer', 16, 25)
    ctx.fillStyle = '#263445'
    ctx.font = '15px monospace'
    ctx.fillText('Directory: /var/log/current', 16, 68)
    ctx.fillText('service-old.log', 16, 103)
    ctx.fillText('access-old.log', 16, 133)
    return canvas.toDataURL('image/png')
  })
  const review = { id: 64001, user_id: 42, username: 'tester', score: 3, version: '0.0.9',
    content: '先打开日志列表，再切换目录；没有刷新文件列表。', status: 'visible', updated_ms: Date.now(),
    attachments: [{ id: 7001, mime: 'image/png', width: 400, height: 180, size_bytes: 2000, url: screenshot,
      annotations: [{ shape_type: 'rect', x: 0.2, y: 0.25, width: 0.4, height: 0.3, color: '#ff0000', label: '问题区域' }] }] }
  for (const [page, size] of [[p, 'desktop'], [m, 'mobile']]) {
    await page.route('**' + feedbackApi + '/reviews', route => route.fulfill({ json: { ok: true } }))
    await page.route('**' + feedbackApi + '/reviews?**', route => route.fulfill({ json: {
      items: [review], total: 1, summary: { rating_avg: 3, rating_count: 1, review_count: 1 }, mine: null,
    } }))
    await page.route('**' + feedbackApi + '/feedback-projects', route => route.fulfill({ json: { ok: true, data: [
      { id: feedbackProjectId, project_name: '日志查看器原开发项目', base_version: '0.1.0', linked: true,
        session_target: { devid: 'dev1', agent: 'codebuddy' } },
    ] } }))
    await page.route('**' + feedbackApi + '/reviews/' + review.id + '/feedback-history', route => route.fulfill({ json: {
      ok: true, data: { analyses: [], events: [] },
    } }))
    await page.route('**' + feedbackApi + '/reviews/' + review.id + '/feedback-analyze', route => route.fulfill({ json: {
      ok: true, analysis_id: 8001, data: { problem: '截图红框区域未刷新', evidence: ['红框区域显示旧内容'], acceptance: ['切换目录后列表更新'] },
    } }))
    await page.route('**' + feedbackApi + '/reviews/' + review.id + '/feedback-confirm', route => route.fulfill({ json: {
      ok: true, data: { id: 9001, review_id: review.id, attachment_id: 7001, analysis_id: 8001, project_id: feedbackProjectId },
    } }))
    await page.route('**' + feedbackApi, route => route.fulfill({ json: {
      id: 'ai-log-viewer', name: '日志查看器', kind: 'agent', state: 'published',
      versions: [{ version: '0.1.0', arch: 'x86_64', state: 'published', size: 24000, mtime_ms: review.updated_ms }],
    } }))
    await page.goto(h.A + '/#/plugins/agent/ai-log-viewer?tab=reviews')
    const composer = page.locator('.rev-composer')
    const reviewText = composer.locator('textarea')
    await reviewText.waitFor({ timeout: 15000 })
    await page.waitForFunction(() => !document.querySelector('.rev-composer textarea').disabled)
    const description = '粘贴截图时列表没有刷新'
    await reviewText.focus()
    await page.evaluate(text => navigator.clipboard.writeText(text), description)
    await page.keyboard.press('Control+V')
    h.check(size + ' 评论框仍可粘贴纯文字', (await reviewText.inputValue()) === description)
    const secondScreenshot = await page.evaluate(() => {
      const canvas = document.createElement('canvas')
      canvas.width = 320
      canvas.height = 160
      const ctx = canvas.getContext('2d')
      ctx.fillStyle = '#fff4e6'
      ctx.fillRect(0, 0, 320, 160)
      ctx.fillStyle = '#ad4b00'
      ctx.font = 'bold 18px sans-serif'
      ctx.fillText('Directory changed', 18, 42)
      ctx.fillText('/var/log/archive', 18, 82)
      ctx.fillText('no refresh', 18, 122)
      return canvas.toDataURL('image/png')
    })
    await pasteScreenshot(page, review.attachments[0].url)
    const firstPreview = composer.getByAltText('待提交的问题截图 1')
    await firstPreview.waitFor({ timeout: 5000 })
    await pasteScreenshot(page, secondScreenshot)
    const secondPreview = composer.getByAltText('待提交的问题截图 2')
    await secondPreview.waitFor({ timeout: 5000 })
    h.check(size + ' 两张不同截图同时保留', await composer.locator('.rev-composer-image').count() === 2)
    await pasteScreenshot(page, review.attachments[0].url)
    await page.getByText('这张截图已添加', { exact: true }).waitFor()
    h.check(size + ' 重复截图不会新增或替换', await composer.locator('.rev-composer-image').count() === 2 &&
      await composer.getByAltText('待提交的问题截图 1').count() === 1 &&
      await composer.getByAltText('待提交的问题截图 2').count() === 1)
    await composer.getByRole('button', { name: '查看并标注截图 1' }).click()
    const marker = page.getByRole('dialog', { name: '标注截图 1' })
    const overlay = marker.locator('.rev-image-overlay')
    await marker.getByAltText('用于标注的问题截图').evaluate(img => img.decode())
    await overlay.scrollIntoViewIfNeeded()
    const box = await overlay.boundingBox()
    await page.mouse.move(box.x + box.width * 0.04, box.y + box.height * 0.46)
    await page.mouse.down()
    await page.mouse.move(box.x + box.width * 0.48, box.y + box.height * 0.8)
    await page.mouse.up()
    await marker.getByText('已标注 1 / 16 个区域', { exact: false }).waitFor()
    await marker.screenshot({ path: process.env.UI_ARTIFACTS + '/plugin-review-mark-' + size + '.png', animations: 'disabled' })
    await marker.getByRole('button', { name: '完成' }).click()
    await marker.waitFor({ state: 'hidden' })
    await composer.getByText('1 个红框', { exact: true }).waitFor()
    await reviewText.focus()
    await page.keyboard.press('End')
    await page.keyboard.insertText('。')
    h.check(size + ' 粘贴多图后仍可继续输入', (await reviewText.inputValue()) === description + '。')
    await composer.evaluate(el => el.scrollIntoView({ block: 'center' }))
    await composer.screenshot({ path: process.env.UI_ARTIFACTS + '/plugin-review-paste-' + size + '.png', animations: 'disabled' })
    await page.locator('.rev-form .el-rate__item').nth(2).click()
    const [submission] = await Promise.all([
      page.waitForRequest(req => req.method() === 'POST' && new URL(req.url()).pathname === feedbackApi + '/reviews'),
      page.getByRole('button', { name: '提交评分' }).click(),
    ])
    const body = submission.postDataJSON()
    const decoded = (entry) => Buffer.from(entry.image_base64 || '', 'base64')
    const [first, second] = body.images || []
    const firstPng = decoded(first)
    const secondPng = decoded(second)
    const [rect] = first?.annotations || []
    h.check(size + ' 两张截图按顺序与文字一次提交', body.content === description + '。' && body.images?.length === 2 &&
      first.image_mime === 'image/png' && second.image_mime === 'image/png' &&
      firstPng.length > 24 && secondPng.length > 24 &&
      firstPng.subarray(0, 8).toString('hex') === '89504e470d0a1a0a' &&
      secondPng.subarray(0, 8).toString('hex') === '89504e470d0a1a0a' &&
      first.annotations?.length === 1 && second.annotations?.length === 0 && rect.shape_type === 'rect' && rect.color === '#ff0000')
    await page.getByRole('button', { name: '采纳并迭代' }).click({ timeout: 15000 })
    const dialog = page.getByRole('dialog', { name: '采纳插件反馈' })
    await dialog.getByText('先打开日志列表，再切换目录；没有刷新文件列表。').waitFor()
    await dialog.screenshot({ path: process.env.UI_ARTIFACTS + '/plugin-feedback-' + size + '-adopt.png', animations: 'disabled' })
    await dialog.getByRole('button', { name: '到 IDE 确认' }).click()
    const panel = page.locator('.feedback-context').first()
    await panel.getByText('源码基线', { exact: true }).waitFor()
    h.check(size + ' 反馈和源码基线区分显示', (await panel.innerText()).includes('0.0.9') && (await panel.innerText()).includes('0.1.0'))
    h.check(size + ' 反馈截图和红框已回显', (await panel.locator('.feedback-image').count()) === 1 &&
      (await panel.locator('.feedback-image-overlay rect').count()) === 1)
    const confirm = page.getByRole('button', { name: '确认采纳并启动迭代' })
    h.check(size + ' 采纳不会自动启动或发布', await confirm.isVisible() &&
      await page.getByText('发布到插件中心', { exact: true }).count() === 0 &&
      await page.locator('.pipeline-job').count() === 0)
    const analyze = page.getByRole('button', { name: '分析截图', exact: true })
    await analyze.click()
    await page.getByText('截图红框区域未刷新', { exact: false }).waitFor()
    h.check(size + ' 维护者可查看截图分析结果', (await panel.innerText()).includes('截图红框区域未刷新'))
    const acknowledge = page.locator('.feedback-confirm-row .el-checkbox').filter({ hasText: '我已核对截图' })
    await acknowledge.click()
    await page.getByRole('button', { name: '确认分析并绑定源码基线', exact: true }).click()
    await page.getByText('已确认，可提交给编程 Agent', { exact: true }).waitFor()
    h.check(size + ' 分析确认后才允许启动迭代', (await panel.innerText()).includes('已确认，可提交给编程 Agent'))
    await panel.scrollIntoViewIfNeeded()
    await page.screenshot({ path: process.env.UI_ARTIFACTS + '/plugin-feedback-' + size + '-confirm.png', animations: 'disabled' })
    if (size === 'mobile') {
      await confirm.scrollIntoViewIfNeeded()
      await page.screenshot({ path: process.env.UI_ARTIFACTS + '/plugin-feedback-mobile-actions.png', animations: 'disabled' })
    }
  }
  await b.close()
  h.finish()
})()
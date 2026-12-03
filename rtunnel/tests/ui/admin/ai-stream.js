// AI 对话流式：SSE 增量拼接、工具状态、停止、复制、重新生成
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, {
    viewport: { width: 1280, height: 900 },
    permissions: ['clipboard-read', 'clipboard-write'],
  })

  const cfg = {
    subject: 'user:1', saved: true, provider: 'custom', endpoint: 'http://127.0.0.1:9/v1',
    model: 'fake-model', key_set: true, key_hint: 'sk-***', ready: true, insecure: false,
    tools: 3, tools_total: 20,
    providers: [{ key: 'custom', label: '自定义 / 网关', endpoint: '', model: '', hint: '' }],
  }

  await p.route(/\/api\/v1\/ai\/config$/, (route) => route.fulfill({
    status: 200, contentType: 'application/json', body: JSON.stringify(cfg),
  }))
  await p.route(/\/api\/v1\/ai\/sessions(\?|$)/, (route) => route.fulfill({
    status: 200, contentType: 'application/json', body: JSON.stringify({ items: [], has_more: false }),
  }))
  await p.route(/\/api\/v1\/agents\?/, (route) => route.fulfill({
    status: 200, contentType: 'application/json',
    body: JSON.stringify({ items: [], total: 0, online: 0, offline: 0 }),
  }))

  const bodies = []
  let mode = 'stream'
  const sse = [
    'event: open\ndata: {"session_id":42}\n\n',
    'event: status\ndata: {"phase":"thinking"}\n\n',
    'event: status\ndata: {"phase":"tool","name":"list_devices"}\n\n',
    'event: delta\ndata: {"text":"先看结论："}\n\n',
    'event: delta\ndata: {"text":"两台设备在线。"}\n\n',
    'event: done\ndata: {"reply":"先看结论：两台设备在线。","actions":[],' +
      '"tools":[{"name":"list_devices","args":{},"ok":true}],"rounds":2,' +
      '"usage":{"prompt_tokens":30,"completion_tokens":12},"session_id":42}\n\n',
  ].join('')

  await p.route(/\/api\/v1\/ai\/chat$/, async (route) => {
    bodies.push(JSON.parse(route.request().postData() || '{}'))
    if (mode === 'hang') {
      // 永不返回：用来验证“停止”是客户端中断而不是等超时
      await new Promise(() => {})
      return
    }
    route.fulfill({ status: 200, contentType: 'text/event-stream', body: sse })
  })

  await h.login(p)
  await p.goto(h.A + '/#/assistant')
  await p.waitForSelector('.ai-chat', { timeout: 20000 })
  await p.waitForTimeout(500)

  const ta = p.locator('.composer textarea')
  await ta.fill('现在有几台设备在线')
  await p.click('.send-btn')
  await p.waitForTimeout(1200)

  h.check('请求声明了 stream', bodies.length === 1 && bodies[0].stream === true, bodies[0] && bodies[0].stream)
  const bubble = p.locator('.msg.assistant .bubble').last()
  const text = await bubble.innerText()
  h.check('两个增量拼成完整回答', text.includes('先看结论：两台设备在线。'), text)
  h.check('done 后显示轮次与 tokens', text.includes('2 轮') && text.includes('12 tokens'), text)
  h.check('工具调用有标签', (await bubble.locator('.tool').count()) === 1)
  h.check('完成后有复制入口', (await bubble.locator('.msg-ops button', { hasText: '复制' }).count()) === 1)

  await bubble.locator('.msg-ops button', { hasText: '复制' }).click()
  await p.waitForTimeout(300)
  const clip = await p.evaluate(() => navigator.clipboard.readText())
  h.check('复制的是正文', clip === '先看结论：两台设备在线。', clip)

  // 重新生成：不重复插入用户消息
  await bubble.locator('.msg-ops button', { hasText: '重新生成' }).click()
  await p.waitForTimeout(1000)
  h.check('重新生成再发一次', bodies.length === 2, bodies.length)
  const msgs = bodies[1].messages || []
  h.check('重发不含重复的助手消息', msgs.length === 1 && msgs[0].role === 'user', JSON.stringify(msgs))

  // 停止：请求挂住时点停止，应立刻回到可发送状态并保留“已停止”标记
  mode = 'hang'
  await ta.fill('这个回答会很慢')
  await p.click('.send-btn')
  await p.waitForTimeout(500)
  h.check('生成中按钮变停止', (await p.locator('.send-btn', { hasText: '停止' }).count()) === 1)
  await p.click('.send-btn')
  await p.waitForTimeout(600)
  h.check('停止后回到发送', (await p.locator('.send-btn', { hasText: '发送' }).count()) === 1)
  const stopped = await p.locator('.msg.assistant').last().innerText()
  h.check('停止有明确标记', /已停止生成/.test(stopped), stopped)
  h.check('停止后可以重新生成', (await p.locator('.msg-ops button', { hasText: '重新生成' }).count()) >= 1)

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

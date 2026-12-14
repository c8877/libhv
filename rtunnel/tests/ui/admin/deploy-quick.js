// 运维 → 部署 → 一键安装：生成临时 atk + curl 命令（后端用 route 拦截）
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { ctx, page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await ctx.grantPermissions(['clipboard-read', 'clipboard-write']).catch(() => {})
  await h.login(p)

  let posted = null
  const expires = Date.now() + 30 * 60000
  await p.route(/\/api\/v1\/deploy\/install-token$/, (route) => {
    posted = JSON.parse(route.request().postData() || '{}')
    const relay = posted.component === 'relay'
    const q = relay
      ? '?component=relay&admin=' + encodeURIComponent(posted.admin_addr) +
        '&data_port=' + posted.data_port + '&tls=' + (posted.tls ? '1' : '0')
      : '?server=' + encodeURIComponent(posted.server) +
        (posted.allow ? '&allow=' + encodeURIComponent(posted.allow) : '')
    route.fulfill({
      status: 200,
      contentType: 'application/json',
      body: JSON.stringify({
        token: 'atk-testtoken',
        component: relay ? 'relay' : 'agent',
        variant: relay ? 'relay' : posted.variant,
        expires_at_ms: expires,
        url: 'https://relay:9443/install/atk-testtoken' + q,
        command: "curl -fsSLk 'https://relay:9443/install/atk-testtoken" + q + "' | " +
          (relay ? 'sudo sh' : 'sh'),
        device_token: relay ? undefined : 'dtk-testtoken…',
      }),
    })
  })

  let dlPosted = null
  let dlSeq = 0
  const dlExpires = Date.now() + 10 * 60000
  await p.route(/\/api\/v1\/deploy\/download-options\?component=(agent|client|relay)$/, (route) => {
    const url = route.request().url()
    const comp = url.includes('component=client') ? 'client'
      : url.includes('component=relay') ? 'relay' : 'agent'
    const items = comp === 'client'
      ? [
        { version: '1.4.366', arch: 'x86_64', filename: 'rtunnel-client-1.4.366-x86_64.tar.gz', size: 1258291 },
        { version: '1.4.360', arch: 'x86_64', filename: 'rtunnel-client-1.4.360-x86_64.tar.gz', size: 1200000 },
        { version: '1.4.360', arch: 'aarch64', filename: 'rtunnel-client-1.4.360-aarch64.tar.gz', size: 1180000 },
      ]
      : comp === 'relay'
      ? [
        { version: '1.4.363', arch: 'x86_64', filename: 'rtunnel-relay-1.4.363-x86_64.tar.gz', size: 8111724 },
        { version: '1.4.363', arch: 'aarch64', filename: 'rtunnel-relay-1.4.363-aarch64.tar.gz', size: 7900000 },
      ]
      : [
        { version: '1.4.363', arch: 'x86_64', variant: 'web', filename: 'rtunnel-agent-web-1.4.363-x86_64.tar.gz', size: 2411724 },
        { version: '1.4.363', arch: 'x86_64', variant: 'lite', filename: 'rtunnel-agent-lite-1.4.363-x86_64.tar.gz', size: 1500000 },
      ]
    route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify({ component: comp, items }) })
  })
  await p.route(/\/api\/v1\/deploy\/download$/, (route) => {
    dlPosted = JSON.parse(route.request().postData() || '{}')
    dlSeq++
    const name = dlPosted.component === 'client'
      ? `rtunnel-client-${dlPosted.version || '1.4.366'}-${dlPosted.arch}.tar.gz`
      : dlPosted.component === 'relay'
      ? `rtunnel-relay-${dlPosted.version || '1.4.363'}-${dlPosted.arch}.tar.gz`
      : `rtunnel-agent-${dlPosted.variant || 'web'}-${dlPosted.version || '1.4.363'}-${dlPosted.arch}.tar.gz`
    route.fulfill({
      status: 200,
      contentType: 'application/json',
      body: JSON.stringify({
        ok: true,
        url: `https://relay:9443/download/dl-test${dlSeq}?e=${dlExpires}`,
        component: dlPosted.component,
        filename: name,
        size: 2411724,
        arch: dlPosted.arch,
        variant: dlPosted.variant,
        version: dlPosted.version || (dlPosted.component === 'agent' ? '1.4.363' : '1.4.366'),
        expires_at_ms: dlExpires,
        ttl_seconds: 600,
      }),
    })
  })

  await p.goto(h.A + '/#/deploy')
  await p.waitForSelector('.dep-form', { timeout: 20000 })
  await p.waitForTimeout(500)

  const tabs = await p.locator('.el-tabs__item').allInnerTexts()
  h.check('有一键安装页签', tabs.some((t) => t.includes('一键安装')), tabs)

  await p.locator('.el-tabs__item', { hasText: '一键安装' }).click()
  await p.waitForTimeout(500)
  const pane = p.locator('.el-tab-pane:visible')
  h.check('页签内容可见', (await pane.innerText()).includes('只需要 Linux'))
  h.check('没有生成前不显示命令', (await p.locator('pre.cmd').count()) === 0)

  // 默认 relay 地址取当前管理台主机的 18443
  const serverVal = await pane.locator('.el-form-item', { hasText: 'relay 地址' })
    .locator('input').first().inputValue()
  h.check('默认 relay 地址', /:18443$/.test(serverVal), serverVal)

  // 选 lite + 10 分钟，生成
  await pane.locator('.el-radio-button', { hasText: 'lite' }).click()
  await pane.locator('.el-form-item', { hasText: '令牌有效期' }).locator('.el-select').click()
  await p.locator('.el-select-dropdown__item:visible', { hasText: '10 分钟' }).click()
  await p.waitForTimeout(300)
  await pane.locator('button', { hasText: '生成安装命令' }).click()
  await p.waitForTimeout(900)

  h.check('请求带上变体与有效期',
    posted && posted.variant === 'lite' && posted.ttl_minutes === 10, posted)
  h.check('请求带上 relay 地址与端口',
    posted && /:18443$/.test(posted.server) && posted.allow === '22', posted)

  const cmd = await p.locator('pre.cmd').innerText()
  h.check('命令是 curl | sh', /^curl -fsSLk .*\/install\/atk-testtoken.*\| sh$/.test(cmd.trim()), cmd)
  h.check('命令里带 relay 地址', cmd.includes('server='), cmd)

  const meta = await p.locator('.cmdmeta').innerText()
  h.check('显示剩余有效期', /剩余|已过期/.test(meta), meta)
  h.check('显示变体', meta.includes('lite'), meta)
  h.check('显示到期时间', meta.includes('到期'), meta)
  h.check('显示设备令牌前缀', meta.includes('设备令牌') && meta.includes('dtk-'), meta)

  const alert = await p.locator('.el-alert__title').first().innerText()
  h.check('提示令牌只能用一次', alert.includes('不能登录管理台'), alert)

  // 复制按钮把命令写进剪贴板
  await p.locator('button', { hasText: '复制命令' }).click()
  await p.waitForTimeout(300)
  const clip = await p.evaluate(() => navigator.clipboard.readText().catch(() => ''))
  h.check('复制得到完整命令', clip === cmd.trim(), clip)

  // 重新生成会再请求一次
  posted = null
  await p.locator('button', { hasText: '重新生成' }).click()
  await p.waitForTimeout(700)
  h.check('可以重新生成', posted !== null)

  // relay：同一个页面也能给「另一台 relay」生成安装命令
  await pane.locator('.el-radio-button', { hasText: 'relay（另一台服务端）' }).click()
  await p.waitForTimeout(400)
  const relayText = await pane.innerText()
  h.check('relay 显示数据端口与管理台监听',
    relayText.includes('数据端口') && relayText.includes('管理台监听'), relayText.slice(0, 80))
  h.check('relay 隐藏设备侧字段',
    (await pane.locator('.el-form-item', { hasText: '允许端口' }).count()) === 0)
  await pane.locator('button', { hasText: '生成安装命令' }).click()
  await p.waitForTimeout(700)
  h.check('relay 请求带组件/端口/监听/TLS',
    posted && posted.component === 'relay' && posted.data_port === 18443 &&
    posted.admin_addr === '0.0.0.0:9443' && posted.tls === true && posted.variant === undefined,
    posted)
  const relayCmd = await p.locator('pre.cmd').first().innerText()
  h.check('relay 命令用 sudo 且带 component=relay',
    relayCmd.includes('component=relay') && /\| sudo sh$/.test(relayCmd.trim()), relayCmd)
  h.check('relay 不显示设备令牌',
    !(await p.locator('.cmdmeta').first().innerText()).includes('设备令牌'))
  // 切回 agent，下面的下载区仍按 agent 的变体断言
  await pane.locator('.el-radio-button', { hasText: 'agent（接入设备）' }).click()
  await p.waitForTimeout(300)

  // 一次性下载：agent 默认取最新，命令可直接执行
  h.check('下载区可见', (await pane.innerText()).includes('直接下载安装包'))
  await pane.locator('button', { hasText: '生成下载链接' }).click()
  await p.waitForTimeout(700)
  h.check('agent 下载请求带组件/架构/变体/最新版本',
    dlPosted && dlPosted.component === 'agent' && dlPosted.arch === 'x86_64' &&
    dlPosted.variant === 'lite' && dlPosted.version === '1.4.363', dlPosted)
  const dlCmd = (await p.locator('pre.cmd').last().innerText()).trim()
  // 现在是「下载 + 解压 + 安装」三行：第一行必须是可直接执行的 curl，后面两步也要在
  const dlLines = dlCmd.split('\n').map((x) => x.trim())
  h.check('下载区给出可执行 curl 命令',
    /^curl -k 'https:\/\/relay:9443\/download\/dl-test1\?e=\d+' -o 'rtunnel-agent-lite-1\.4\.363-x86_64\.tar\.gz'$/
      .test(dlLines[0] || '') && dlLines.some((x) => x.includes('install.sh')), dlCmd)
  const dlClip = await p.evaluate(() => navigator.clipboard.readText().catch(() => ''))
  h.check('复制得到完整下载命令', dlClip === dlCmd, dlClip)
  await pane.locator('button', { hasText: '只复制链接' }).click()
  await p.waitForTimeout(300)
  const dlUrlClip = await p.evaluate(() => navigator.clipboard.readText().catch(() => ''))
  h.check('只复制链接得到 URL', /^https:\/\/relay:9443\/download\/dl-test1\?e=\d+$/.test(dlUrlClip), dlUrlClip)
  const dlMeta = await p.locator('.cmdmeta').last().innerText()
  h.check('下载区显示剩余有效期', /剩余|已过期/.test(dlMeta), dlMeta)
  h.check('下载区显示版本架构与文件名',
    dlMeta.includes('1.4.363') && dlMeta.includes('x86_64') &&
    dlMeta.includes('rtunnel-agent-lite') && dlMeta.includes('下载一次后失效'), dlMeta)

  // client：版本、架构都能选，选中旧版本后按该版本生成
  await pane.locator('.el-radio-button', { hasText: 'client' }).click()
  await p.waitForTimeout(700)
  const clientVer = await pane.locator('.dq-dl .el-select').first().innerText()
  h.check('client 默认选中最新的具体版本', clientVer.includes('1.4.366') && clientVer.includes('最新'), clientVer)
  h.check('切到 client 会重新取可下载版本',
    (await pane.locator('.dq-dl-note').innerText()).includes('client 装在本机'))
  await pane.locator('.dq-dl .el-select').first().click()
  await p.waitForSelector('.el-select-dropdown__item:visible', { timeout: 5000 })
  const clientVers = await p.locator('.el-select-dropdown__item:visible').allInnerTexts()
  h.check('client 版本下拉包含历史版本',
    clientVers.some((t) => t.trim() === '1.4.366（最新）') && clientVers.some((t) => t.trim() === '1.4.360'),
    clientVers)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(200)

  await pane.locator('.dq-dl .el-select').first().click()
  await p.waitForSelector('.el-select-dropdown__item:visible', { timeout: 5000 })
  await p.locator('.el-select-dropdown__item:visible', { hasText: '1.4.360' }).first().click()
  await p.waitForTimeout(400)
  await pane.locator('button', { hasText: '生成下载链接' }).click()
  await p.waitForTimeout(700)
  h.check('client 下载请求带版本与架构',
    dlPosted && dlPosted.component === 'client' && dlPosted.version === '1.4.360' &&
    dlPosted.arch === 'x86_64' && dlPosted.variant === '', dlPosted)
  const clientCmd = (await p.locator('pre.cmd').last().innerText()).trim()
  h.check('client 命令用所选版本的文件名',
    /-o 'rtunnel-client-1\.4\.360-x86_64\.tar\.gz'$/.test(clientCmd), clientCmd)

  await pane.locator('button', { hasText: '生成下载链接' }).click()
  await p.waitForTimeout(600)
  h.check('再次点击生成新链接', dlSeq === 3, dlSeq)

  // relay 也能直接下载安装包，命令带解压 + install.sh
  await pane.locator('.dq-dl .el-radio-button', { hasText: 'relay' }).click()
  await p.waitForTimeout(700)
  await pane.locator('button', { hasText: '生成下载链接' }).click()
  await p.waitForTimeout(700)
  h.check('relay 下载请求带组件与最新版本',
    dlPosted && dlPosted.component === 'relay' && dlPosted.version === '1.4.363' &&
    dlPosted.arch === 'x86_64' && dlPosted.variant === '', dlPosted)
  const relayDlCmd = (await p.locator('pre.cmd').last().innerText()).trim()
  h.check('relay 下载命令含解压与 install.sh',
    /rtunnel-relay-1\.4\.363-x86_64\.tar\.gz/.test(relayDlCmd) &&
    relayDlCmd.includes('install.sh'), relayDlCmd)

  await h.shot(p, 'deploy-quick')
  h.check('没有 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

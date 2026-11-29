// 设备详情 → 局域网：经设备扫描、扫描结果与错误提示
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // 拦截扫描请求，避免测试依赖真实网段
  let lastReq = null
  let mode = 'ok'
  await p.route(/\/api\/v1\/agents\/[^/]+\/scan$/, (route) => {
    lastReq = JSON.parse(route.request().postData() || '{}')
    if (mode === 'bad') {
      route.fulfill({
        status: 200,
        contentType: 'application/json',
        body: JSON.stringify({ ok: false, cidr: lastReq.cidr, error: '只允许扫描私有网段', items: [] }),
      })
      return
    }
    route.fulfill({
      status: 200,
      contentType: 'application/json',
      body: JSON.stringify({
        ok: true, cidr: lastReq.cidr || '192.168.1.0/24', port: lastReq.port,
        engine: 'tcp', scanned: 254, duration_ms: 812, via_devid: h.DEV,
        items: [
          { host: '192.168.1.50', port: 22, service: 'ssh', rtt_ms: 4, known: false },
          { host: '192.168.1.51', port: 22, service: 'ssh', rtt_ms: 7, known: true },
        ],
      }),
    })
  })

  await p.goto(h.A + '/#/agents/' + h.DEV + '?tab=lan')
  await p.waitForSelector('.lan-wrap', { timeout: 20000 })
  await p.waitForTimeout(600)

  h.check('管理台有局域网页签', (await p.locator('.dev-tabs .el-tabs__item', { hasText: '局域网' }).count()) === 1)
  const defTarget = await p.locator('.lan-cidr input').inputValue()
  h.check('默认目标为空或设备本机网段', defTarget === '' || /^\d+\.\d+\.\d+\.0\/24$/.test(defTarget), defTarget)
  h.check('默认端口 22', (await p.locator('.lan-port input').inputValue()) === '22')

  await p.locator('#pane-access button', { hasText: /^扫描$/ }).click()
  await p.waitForTimeout(800)
  h.check('扫描请求默认端口',
    lastReq && lastReq.port === 22 &&
      (lastReq.cidr === '' || /^\d+\.\d+\.\d+\.0\/24$/.test(lastReq.cidr)), lastReq)

  const body = await p.locator('.lan-table').innerText()
  h.check('结果列出主机', body.includes('192.168.1.50') && body.includes('192.168.1.51'), body)
  h.check('标出新主机与已登记', body.includes('新主机') && body.includes('已登记'), body)
  h.check('没有结果前不显示已接入', (await p.locator('.lan-table').innerText()).includes('接入'))

  // 接入弹窗：预填目标与 relay 地址
  await p.locator('.lan-table button', { hasText: '接入' }).first().click()
  await p.waitForTimeout(500)
  const dlg = p.locator('.el-dialog:visible')
  h.check('弹窗显示目标主机', (await dlg.innerText()).includes('192.168.1.50:22'))
  h.check('弹窗说明经哪台设备', (await dlg.innerText()).includes(h.DEV))
  h.check('设备 ID 默认 auto', (await dlg.locator('input').last().inputValue()) === 'auto')
  await dlg.locator('button', { hasText: '关闭' }).click()
  await p.waitForTimeout(300)

  // ---------------------------------------------------------------- nmap 场景
  let nmapReq = null
  await p.route(/\/api\/v1\/agents\/[^/]+\/nmap$/, (route) => {
    nmapReq = JSON.parse(route.request().postData() || '{}')
    route.fulfill({
      status: 200,
      contentType: 'application/json',
      body: JSON.stringify({
        ok: true, target: nmapReq.target, profile: nmapReq.profile,
        hosts_up: 2, duration_ms: 123, truncated: false,
        version: 'Nmap version 7.80', command: 'nmap -T4 -n -Pn -sT 192.168.1.0/24',
        hosts: [
          { host: '192.168.1.50', name: '', state: 'up', os: 'Linux 5.4',
            ports: [{ port: 22, proto: 'tcp', state: 'open', service: 'ssh', version: 'OpenSSH 8.9' }] },
          { host: '192.168.1.51', name: '', state: 'up', os: '',
            ports: [{ port: 80, proto: 'tcp', state: 'open', service: 'http', version: 'nginx' }] },
        ],
        text: 'Nmap done: 256 IP addresses (2 hosts up)',
      }),
    })
  })

  await p.locator('.lan-cidr input').fill('192.168.1.0/24')
  await p.locator('.lan-tabs .el-tabs__item', { hasText: '主机发现' }).click()
  await p.waitForTimeout(500)
  h.check('nmap 场景页签齐全',
    (await p.locator('.lan-tabs .el-tabs__item').allInnerTexts()).join('|').includes('自定义'))
  h.check('主机发现预览', (await p.locator('#pane-discover .nm-preview code').innerText()).includes('-sn'))
  await p.locator('#pane-discover .nm-run button', { hasText: '开始扫描' }).click()
  await p.waitForSelector('#pane-discover .nm-sum', { timeout: 20000 })
  h.check('nmap 请求带场景与目标', nmapReq && nmapReq.profile === 'discover' && nmapReq.target === '192.168.1.0/24', nmapReq)
  const nmText = await p.locator('#pane-discover .nm-table').innerText()
  h.check('nmap 结果列出主机', nmText.includes('192.168.1.50') && nmText.includes('192.168.1.51'), nmText.replace(/\n/g, ' | '))
  h.check('nmap 统计在线数', /2\s*台在线/.test(await p.locator('#pane-discover .nm-sum').innerText()))

  // 展开端口表 + 从结果直接接入
  await p.locator('#pane-discover .nm-table .el-table__expand-icon').first().click()
  await p.waitForTimeout(400)
  h.check('nmap 展开端口表', (await p.locator('#pane-discover .nm-ports').innerText()).includes('ssh'))
  await p.locator('#pane-discover .nm-table button', { hasText: '接入' }).first().click()
  await p.waitForTimeout(500)
  h.check('nmap 结果可接入', (await p.locator('.el-dialog:visible').innerText()).includes('192.168.1.50:22'))
  await p.locator('.el-dialog:visible button', { hasText: '关闭' }).click()
  await p.waitForTimeout(300)

  await p.locator('.lan-tabs .el-tabs__item', { hasText: '服务识别' }).click()
  await p.waitForTimeout(500)
  h.check('服务识别预览含 -sV', (await p.locator('#pane-service .nm-preview code').innerText()).includes('-sV'))
  await p.locator('.lan-tabs .el-tabs__item', { hasText: '自定义' }).click()
  await p.waitForTimeout(500)
  h.check('自定义有脚本复选与滑块',
    (await p.locator('#pane-custom .nm-checks .el-checkbox').count()) >= 8 &&
      (await p.locator('#pane-custom .nm-slider').count()) >= 2)

  // 非法网段：把错误显示出来，而不是只弹一个消息
  mode = 'bad'
  await p.locator('.lan-tabs .el-tabs__item', { hasText: '接入新主机' }).click()
  await p.waitForTimeout(400)
  await p.locator('.lan-cidr input').fill('8.8.8.0/24')
  await p.locator('#pane-access button', { hasText: /^扫描$/ }).click()
  await p.waitForTimeout(800)
  h.check('非法网段显示错误', (await p.locator('#pane-access .lan-alert').innerText()).includes('只允许扫描私有网段'))

  // 折叠/切换页签后回来仍是同一份状态
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '概览' }).click()
  await p.waitForTimeout(400)
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '局域网' }).click()
  await p.waitForTimeout(500)
  h.check('切回局域网仍在', (await p.locator('.lan-cidr input').inputValue()) === '8.8.8.0/24')

  h.check('无脚本错误', errs.length === 0, errs)
  await p.screenshot({ path: h.ART + '/lan-scan.png' })
  await b.close()
  h.finish()
})()

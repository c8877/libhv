// 系统 → 证书：自动 / 手动两种签发页，控件类型与参数完整性
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })
  await h.login(p)

  const issued = []
  await p.route(/\/api\/v1\/certs\/issue$/, async (route) => {
    issued.push(JSON.parse(route.request().postData() || '{}'))
    return route.continue()
  })

  await p.goto(h.A + '/#/certs')
  await p.waitForSelector('.gen-tabs', { timeout: 20000 })
  await p.waitForTimeout(600)

  const tabs = await p.locator('.gen-tabs .el-tabs__item').allInnerTexts()
  h.check('三个页签：自动/手动/CSR', tabs.join(',') === '自动,手动,CSR 签名', tabs)

  // ---- 自动：只选设备就能签 ----
  const sel = p.locator('.auto-form .el-select')
  h.check('自动页只有设备一项输入', (await p.locator('.auto-form .el-form-item').count()) === 2)
  const inp = sel.locator('input').first()
  await inp.click()
  await inp.fill('uicert1')
  await p.waitForTimeout(300)
  await inp.press('Enter')
  await p.waitForTimeout(300)
  await p.locator('.auto-form button', { hasText: '签发设备证书' }).click()
  await p.waitForSelector('.result', { timeout: 15000 })
  await p.waitForTimeout(400)

  const auto = issued[issued.length - 1] || {}
  h.check('自动签发只传身份相关字段', auto.cn === 'uicert1' && auto.days === 90 &&
    auto.key_type === 'ec' && Array.isArray(auto.sans) && auto.sans.length === 1,
  JSON.stringify(auto))
  h.check('结果给 crt/key/CA 三个下载', (await p.locator('.result-actions button').count()) === 3)
  h.check('结果带 agent 参数片段',
    (await p.locator('.agent-args code').innerText()).includes('--tls-cert uicert1.crt'))

  // 台账出现新证书
  const row = p.locator('.el-table__body tr', { hasText: 'uicert1' })
  h.check('台账有新证书', (await row.count()) >= 1)

  // ---- 手动：所有参数都是控件 ----
  await p.locator('.gen-tabs .el-tabs__item', { hasText: '手动' }).click()
  await p.waitForTimeout(400)
  const form = p.locator('.manual-form')
  h.check('用途是单选按钮组', (await form.locator('.el-radio-group').count()) >= 1)
  h.check('有效期是滑块', (await form.locator('.el-slider').count()) === 1)
  h.check('算法/曲线用下拉', (await form.locator('.el-select').count()) >= 2, await form.locator('.el-select').count())
  h.check('用途用复选框', (await form.locator('.el-checkbox').count()) >= 6, await form.locator('.el-checkbox').count())
  h.check('SAN 可增删', (await form.locator('.san-add').count()) === 1)

  await form.locator('input[maxlength="64"]').first().fill('uicert2')
  await form.locator('.san-val input').first().fill('uicert2')
  // 加一个 IP SAN，验证多 SAN 表单
  await form.locator('.san-add').click()
  await p.waitForTimeout(150)
  const typeSel = form.locator('.san-row').nth(1).locator('.san-type')
  await typeSel.click()
  await p.waitForTimeout(150)
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item', { hasText: 'IP' }).click()
  await form.locator('.san-row').nth(1).locator('.san-val input').fill('127.0.0.1')

  // 切到服务端：用途默认值要跟着变
  await form.locator('.el-radio-button', { hasText: '服务端' }).click()
  await p.waitForTimeout(200)
  const checked = await form.locator('.el-checkbox.is-checked').allInnerTexts()
  h.check('服务端默认 serverAuth', checked.join(',').includes('serverAuth'), checked)

  await form.locator('.el-radio-button', { hasText: '设备' }).click()
  await p.waitForTimeout(200)
  await form.locator('button', { hasText: '签发' }).first().click()
  await p.waitForTimeout(1200)

  const man = issued[issued.length - 1] || {}
  h.check('手动签发带上全部参数',
    man.cn === 'uicert2' && man.role === 'device' && Array.isArray(man.sans) && man.sans.length === 2 &&
    man.sans[1].type === 'ip' && man.sans[1].value === '127.0.0.1',
  JSON.stringify(man))
  h.check('手动结果身份取第一个 DNS SAN',
    (await p.locator('.result').innerText()).includes('uicert2'))

  // ---- CSR 页签：私钥不出设备 ----
  await p.locator('.gen-tabs .el-tabs__item', { hasText: 'CSR 签名' }).click()
  await p.waitForTimeout(300)
  h.check('CSR 页有文本域与有效期', (await p.locator('.csr-item textarea').count()) === 1 &&
    (await p.locator('.csr-foot .el-input-number').count()) === 1)

  // ---- CA 下载入口 ----
  h.check('台账页头有下载 CA', (await p.locator('.panel-head button', { hasText: '下载 CA' }).count()) >= 1)

  h.check('无脚本错误', errs.length === 0, errs)
  await h.shot(p, 'certs')
  await b.close()
  h.finish()
})().catch((e) => { console.error(e); process.exit(1) })

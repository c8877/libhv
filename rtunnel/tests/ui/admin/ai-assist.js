// 表单 AI 辅助：入口可见性、字段级填入、整表抽屉、DHCP 模式字段、未配置模型的提示
const h = require('../lib/harness')

const NET = {
  ok: true,
  data: {
    backend: 'networkd',
    backend_name: 'systemd-networkd',
    persistent: true,
    config_dir: '/etc/systemd/network',
    interfaces: [
      { ifname: 'lo', state: 'UNKNOWN', addresses: ['127.0.0.1/8'], method: 'none', gateway: '', dns: [] },
      { ifname: 'eth0', state: 'UP', addresses: ['192.168.123.123/24'], method: 'static', gateway: '', dns: [] },
      { ifname: 'eth1', state: 'UP', addresses: ['192.168.1.135/24'], method: 'dhcp', gateway: '192.168.1.1', dns: ['223.5.5.5'] },
    ],
    default_routes: [{ dst: 'default', gateway: '192.168.1.1', dev: 'eth1', metric: 100 }],
    nameservers: ['223.5.5.5'],
  },
}

const SUGGEST = {
  ok: true,
  id: 7781,
  data: {
    summary: '同网段 .200 未被占用，可在 DHCP 池外固定使用',
    fields: {
      cidr: '192.168.123.200/24',
      gateway: '192.168.123.1',
      dns: '223.5.5.5 119.29.29.29',
      rollback: '60',
    },
    reasons: {
      cidr: '.200 在 DHCP 池之外，同网段已用 .123 与网关 .1',
      gateway: '同网段惯例取 .1',
      dns: '沿用设备 resolv.conf 里的地址',
      rollback: '这条链路不是管理通道',
    },
    missing: [],
    warnings: ['eth0 当前没有载波，地址要插上网线后才生效'],
    risk: 'warn',
  },
}

const RULE_SUGGEST = {
  ok: true,
  id: 7782,
  data: {
    summary: '设备离线后重启 agent，冷却 10 分钟，每小时最多 6 次',
    fields: {
      name: '离线后重启 agent',
      event: 'device.offline',
      devid_glob: '*',
      argvText: 'systemctl\nrestart\nrtunnel-agent',
      verifyText: 'systemctl\nis-active\nrtunnel-agent',
      auto_apply: 'false',
      cooldown_s: '600',
      max_per_hour: '6',
      note: '只重启 agent，不动别的服务',
    },
    reasons: {
      argvText: '按 argv 执行，不经过 shell',
      cooldown_s: '离线抖动时避免反复重启',
    },
    missing: [],
    warnings: [],
    risk: 'warn',
  },
}

// CSR 表单：粘进来先解析身份，AI 只定有效期
const CSR_PEM = `-----BEGIN CERTIFICATE REQUEST-----
MIH6MIGhAgEAMBYxFDASBgNVBAMMC1BJTEUtMDAwMjAwMFkwEwYHKoZIzj0CAQYI
KoZIzj0DAQcDQgAEywP7nQt0OqDNVUKh3vEzKcK13Wd8XKisPxBLUSx2gL4/Yl0j
Mj6meewknGkPIyiAWwFBfqOzrXaI5ijNxk9cNKApMCcGCSqGSIb3DQEJDjEaMBgw
FgYDVR0RBA8wDYILUElMRS0wMDAyMDAwCgYIKoZIzj0EAwIDSAAwRQIgLyqkYON5
ypUB0VFGr8wILiRq2/YahnvbWVrPDholnCcCIQCDCQKGxbDkj100qRtvskZ3+3Vx
ZDFMC2gwWFz9mPfohQ==
-----END CERTIFICATE REQUEST-----`

const CSR_SUGGEST = {
  ok: true,
  id: 7783,
  data: {
    summary: '设备证书，签一年',
    fields: { days: '365' },
    reasons: { days: 'CN 是设备标识，按内部设备证书给一年' },
    missing: [],
    warnings: [],
    risk: 'normal',
  },
}

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b, { viewport: { width: 1440, height: 1000 } })

  let failAssist = false
  let lastAsk = null
  let adopted = false
  let editedPost = null
  await p.route('**/api/v1/ai/assist', async (route) => {
    lastAsk = route.request().postDataJSON() || {}
    if (failAssist) {
      return route.fulfill({
        status: 503,
        contentType: 'application/json',
        body: JSON.stringify({ error: '还没配置模型：请在「AI 助手 → 模型设置」里选一家服务商' }),
      })
    }
    const ask = lastAsk || {}
    const body = ask.form_key === 'playbooks.rule.edit' ? RULE_SUGGEST
      : (ask.form_key === 'certs.csr.sign' ? CSR_SUGGEST : SUGGEST)
    return route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(body) })
  })
  await p.route('**/api/v1/ai/assist/edited', async (route) => {
    editedPost = route.request().postDataJSON() || {}
    return route.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' })
  })
  await p.route('**/api/v1/ai/assist/adopt', async (route) => {
    adopted = true
    return route.fulfill({ status: 200, contentType: 'application/json', body: '{"ok":true}' })
  })
  await p.route('**/api/v1/agents/**/sysop', async (route) => {
    const body = route.request().postDataJSON() || {}
    if (body.op === 'info') {
      return route.fulfill({
        status: 200,
        contentType: 'application/json',
        body: JSON.stringify({ ok: true, data: { root: true, priv: 'root', kernel: 'ui-test', tools: {} } }),
      })
    }
    if (body.op === 'net_static' || body.op === 'net_dhcp') {
      return route.fulfill({
        status: 200,
        contentType: 'application/json',
        body: JSON.stringify({ ok: true, data: { ifname: body.params && body.params.ifname, rollback_sec: 0 } }),
      })
    }
    if (body.op === 'net_config') {
      return route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(NET) })
    }
    return route.continue()
  })

  await h.login(p)
  await p.goto(h.A + '/#/agents/' + h.DEV)
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '系统运维' }).click()
  await p.waitForSelector('.sysop', { timeout: 30000 })
  await p.locator('.sysop-cats .el-tabs__item', { hasText: '网络' }).click()
  await p.waitForTimeout(1200)

  const cfgCard = p.locator('.sysop-card').filter({ hasText: '地址配置' }).first()
  await cfgCard.locator('tbody tr').filter({ hasText: 'eth0' }).first().getByRole('button', { name: '配置' }).click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 10000 })
  await p.waitForTimeout(400)
  const dlg = p.locator('.el-dialog:visible')

  // ---- 入口
  h.check('弹窗标题有 AI 标记', (await dlg.innerText()).includes('AI 可填'))
  h.check('三个输入框各有 ✦', (await dlg.locator('.ai-dot').count()) === 4, await dlg.locator('.ai-dot').count())
  h.check('有整表入口', (await dlg.locator('.ai-form-btn').count()) === 1)

  // ---- 字段级：点 ✦ → 生成 → 只改这一个字段
  await dlg.locator('.ai-dot').first().click()
  await p.waitForSelector('.ai-assist-popper:visible', { timeout: 8000 })
  const pop = p.locator('.ai-assist-popper:visible')
  await p.waitForTimeout(400)
  // 字段级不再显示整表那 10 条议题（那是整表入口用的）；自己说一句或直接点生成
  h.check('字段级不显示整表议题', (await pop.locator('.aa-chips .el-button').count()) === 0,
    await pop.locator('.aa-chips .el-button').count())
  await pop.getByRole('button', { name: '生成建议' }).click()
  await p.waitForSelector('.ai-assist-popper:visible .aa-row', { timeout: 8000 })
  h.check('字段级只显示一个字段', (await pop.locator('.aa-row').count()) === 1)
  h.check('显示建议值', (await pop.innerText()).includes('192.168.123.200/24'))
  h.check('带风险提示', (await pop.innerText()).includes('没有载波'))
  h.check('请求按 form_key 取提示词', lastAsk && lastAsk.form_key === 'sysop.network.net_static',
    lastAsk && lastAsk.form_key)
  h.check('字段定义来自提示词库',
    !!(lastAsk && (lastAsk.fields || []).some((f) => f.key === 'cidr' && f.label === '地址/前缀')))
  await pop.getByRole('button', { name: '填入' }).click()
  await p.waitForTimeout(400)
  const cidr = dlg.locator('.el-form-item').filter({ hasText: '地址/前缀' }).locator('input')
  h.check('填入只改本字段', (await cidr.inputValue()) === '192.168.123.200/24', await cidr.inputValue())
  const gw = dlg.locator('.el-form-item').filter({ hasText: '网关' }).locator('input')
  h.check('其它字段没被改', (await gw.inputValue()) === '', await gw.inputValue())
  await p.waitForTimeout(300)
  h.check('填入后回执采纳', adopted)

  // ---- 整表：抽屉逐字段
  await dlg.locator('.ai-form-btn').click()
  const drawer = p.locator('.ai-assist-drawer:visible')
  await drawer.waitFor({ state: 'visible', timeout: 8000 })
  h.check('整表用抽屉展开', (await drawer.boundingBox()).width >= 380)
  h.check('整表打开就有 10 条预设议题', (await drawer.locator('.aa-chips .el-button').count()) === 10,
    await drawer.locator('.aa-chips .el-button').count())
  await drawer.locator('.aa-chips .el-button').first().click()
  await p.waitForSelector('.ai-assist-drawer .aa-row', { timeout: 8000 })
  h.check('整表列出全部字段', (await drawer.locator('.aa-row').count()) === 4,
    await drawer.locator('.aa-row').count())
  await h.shot(p, 'ai-assist-drawer')
  await drawer.getByRole('button', { name: '填入' }).click()
  await p.waitForTimeout(500)
  h.check('整表填入后抽屉关闭', !(await drawer.isVisible()))
  h.check('网关已填入', (await gw.inputValue()) === '192.168.123.1', await gw.inputValue())
  const dns = dlg.locator('.el-form-item').filter({ hasText: 'DNS' }).locator('input')
  h.check('DNS 已填入', (await dns.inputValue()) === '223.5.5.5 119.29.29.29', await dns.inputValue())
  const rb = dlg.locator('.el-form-item').filter({ hasText: '回滚窗口' }).locator('input')
  h.check('回滚窗口是数字', (await rb.inputValue()) === '60', await rb.inputValue())

  // ---- DHCP：只剩回滚窗口可建议
  await dlg.locator('.el-radio-button', { hasText: 'DHCP' }).click()
  await p.waitForTimeout(400)
  h.check('DHCP 模式只留回滚窗口的 ✦', (await dlg.locator('.ai-dot').count()) === 1)

  // ---- 未配置模型：给可读提示，不是空白
  failAssist = true
  await dlg.locator('.el-radio-button', { hasText: '静态' }).click()
  await p.waitForTimeout(300)
  await dlg.locator('.ai-dot').first().click()
  await p.waitForSelector('.ai-assist-popper:visible', { timeout: 8000 })
  const pop2 = p.locator('.ai-assist-popper:visible')
  await pop2.getByRole('button', { name: '生成建议' }).click()
  await p.waitForTimeout(700)
  h.check('未配置时提示去设置模型', (await pop2.innerText()).includes('配置模型'), (await pop2.innerText()).slice(0, 80))
  failAssist = false

  // ---- 别的表单也接上了：添加地址、诊断、防火墙都从库里的 key 取
  await p.keyboard.press('Escape')
  await p.waitForTimeout(300)
  await p.locator('.el-dialog:visible').getByRole('button', { name: '取消' }).click().catch(() => {})
  await p.waitForTimeout(500)
  await p.goto(h.A + '/#/agents/' + h.DEV)
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '系统运维' }).click()
  await p.waitForSelector('.sysop', { timeout: 30000 })
  await p.locator('.sysop-cats .el-tabs__item', { hasText: '网络' }).click()
  await p.waitForTimeout(1200)
  await p.locator('.sysop').getByRole('button', { name: '添加地址' }).first().click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 8000 })
  await p.waitForTimeout(400)
  h.check('添加地址也有 ✦', (await p.locator('.el-dialog:visible .ai-dot').count()) === 1)
  await p.locator('.el-dialog:visible').getByRole('button', { name: '取消' }).click()
  await p.waitForTimeout(300)
  await p.locator('.sysop-cats .el-tabs__item', { hasText: '系统诊断' }).click()
  await p.waitForTimeout(1200)
  h.check('诊断表单有整表入口', (await p.locator('.sysop .ai-form-btn').count()) >= 1)

  // ---- 提示词库页：按 key 检索、能改、能恢复
  await p.goto(h.A + '/#/ai-forms')
  await p.waitForSelector('.el-table tbody tr', { timeout: 20000 })
  const total = await p.locator('.el-table tbody tr').count()
  h.check('提示词库列出内置表单', total >= 10, total)
  await p.locator('.toolbar input').fill('net_static')
  await p.waitForTimeout(400)
  h.check('能按 key 检索', (await p.locator('.el-table tbody tr').count()) === 1)
  await p.locator('.el-table tbody tr').first().getByRole('button', { name: '编辑' }).click()
  await p.waitForSelector('.el-drawer:visible', { timeout: 8000 })
  await p.waitForTimeout(400)
  const edit = p.locator('.el-drawer:visible')
  const mainPrompt = edit.locator('.el-form-item').filter({
    has: p.locator('.el-form-item__label', { hasText: /^提示词$/ }),
  }).locator('textarea').first()
  h.check('编辑抽屉带内置提示词', (await mainPrompt.inputValue()).length > 20)
  h.check('字段级提示词逐个给输入框', (await edit.locator('.fp-row textarea').count()) >= 2,
    await edit.locator('.fp-row textarea').count())
  await mainPrompt.fill('UI 测试改过的提示词')
  await edit.getByRole('button', { name: '保存' }).click()
  await p.waitForTimeout(800)
  h.check('保存后标记为改过', (await p.locator('.el-table tbody tr').first().innerText()).includes('改过'))
  await p.locator('.el-table tbody tr').first().getByRole('button', { name: '编辑' }).click()
  await p.waitForSelector('.el-drawer:visible')
  await p.waitForTimeout(400)
  await p.locator('.el-drawer:visible').getByRole('button', { name: '恢复内置' }).click()
  await p.waitForTimeout(400)
  await p.locator('.el-message-box__btns button').filter({ hasText: '确定' }).click()
  await p.waitForTimeout(800)
  h.check('恢复内置后取消标记', !(await p.locator('.el-table tbody tr').first().innerText()).includes('改过'))
  // 改过一次之后应该有历史版本，并且能回滚
  await p.locator('.el-table tbody tr').first().getByRole('button', { name: '历史' }).click()
  await p.waitForSelector('.el-drawer:visible', { timeout: 8000 })
  await p.waitForTimeout(500)
  const hd = p.locator('.el-drawer:visible')
  h.check('历史里有改之前那一版', (await hd.locator('.el-table tbody tr').count()) >= 1)
  await hd.locator('.el-table tbody tr').first().click()
  await p.waitForTimeout(300)
  h.check('点开能看全文', (await hd.locator('.hist-prompt').innerText()).length > 10)
  await hd.getByRole('button', { name: '回滚到这一版' }).click()
  await p.waitForTimeout(400)
  await p.locator('.el-message-box__btns button').filter({ hasText: '确定' }).click()
  await p.waitForTimeout(900)
  h.check('回滚后抽屉关闭', !(await hd.isVisible()))

  // ---- 提交回执：AI 填入后又改了一个字段，提交时要把改过的字段报上来
  await p.goto(h.A + '/#/agents/' + h.DEV)
  await p.waitForSelector('.dev-tabs', { timeout: 30000 })
  await p.locator('.dev-tabs .el-tabs__item', { hasText: '系统运维' }).click()
  await p.waitForSelector('.sysop', { timeout: 30000 })
  await p.locator('.sysop-cats .el-tabs__item', { hasText: '网络' }).click()
  await p.waitForTimeout(1200)
  await p.locator('.sysop-card').filter({ hasText: '地址配置' }).first()
    .locator('tbody tr').filter({ hasText: 'eth0' }).first().getByRole('button', { name: '配置' }).click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 10000 })
  const dlg2 = p.locator('.el-dialog:visible')
  await dlg2.locator('.ai-form-btn').click()
  const dr2 = p.locator('.ai-assist-drawer:visible')
  await dr2.waitFor({ state: 'visible', timeout: 8000 })
  await dr2.locator('.aa-chips .el-button').first().click()
  await p.waitForSelector('.ai-assist-drawer .aa-row', { timeout: 8000 })
  await dr2.getByRole('button', { name: '填入' }).click()
  await p.waitForTimeout(400)
  const gw2 = dlg2.locator('.el-form-item').filter({ hasText: '网关' }).locator('input')
  await gw2.fill('')
  await dlg2.getByRole('button', { name: '应用' }).click()
  await p.waitForTimeout(800)
  h.check('提交时回报被改过的字段',
    !!editedPost && Array.isArray(editedPost.changed) && editedPost.changed.includes('gateway'),
    JSON.stringify(editedPost))
  h.check('只报改过的，没改的不报',
    !!editedPost && !editedPost.changed.includes('cidr'), JSON.stringify(editedPost))

  // ---- 别的页面也接上了同一套：告警规则整表填入
  await p.goto(h.A + '/#/playbooks')
  await p.waitForSelector('.el-table', { timeout: 20000 })
  await p.waitForTimeout(600)
  await p.getByRole('button', { name: /新建/ }).first().click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 8000 })
  const rdlg = p.locator('.el-dialog:visible')
  h.check('规则弹窗有整表入口', (await rdlg.locator('.ai-form-btn').count()) === 1)
  await rdlg.locator('.ai-form-btn').click()
  const rdr = p.locator('.ai-assist-drawer:visible')
  await rdr.waitFor({ state: 'visible', timeout: 8000 })
  h.check('规则页有 10 条预设议题', (await rdr.locator('.aa-chips .el-button').count()) === 10,
    await rdr.locator('.aa-chips .el-button').count())
  await rdr.locator('.aa-chips .el-button').first().click()
  await p.waitForSelector('.ai-assist-drawer .aa-row', { timeout: 8000 })
  h.check('规则字段来自提示词库', (await rdr.locator('.aa-row').count()) >= 9,
    await rdr.locator('.aa-row').count())
  await rdr.getByRole('button', { name: '填入' }).click()
  await p.waitForTimeout(500)
  h.check('规则名已填入', (await rdlg.locator('.el-form-item').filter({ hasText: '名称' })
    .locator('input').first().inputValue()) === '离线后重启 agent')
  const argv = rdlg.locator('.el-form-item').filter({ hasText: '命令' })
    .locator('textarea').first()
  h.check('命令按行填入', (await argv.inputValue()).includes('rtunnel-agent'))
  const cool = rdlg.locator('.el-form-item').filter({ hasText: '冷却' }).locator('input').first()
  h.check('冷却按整数填入', (await cool.inputValue()) === '600', await cool.inputValue())

  // 每张表不止一个整表入口：名称这类需要判断的字段自己也有 ✦，只改一个字段
  const nameDot = rdlg.locator('.el-form-item').filter({ hasText: '名称' }).locator('.ai-dot').first()
  h.check('规则名称有字段级入口', (await nameDot.count()) === 1)
  await nameDot.click()
  await p.waitForSelector('.ai-assist-popper:visible', { timeout: 8000 })
  const rpop = p.locator('.ai-assist-popper:visible')
  await rpop.getByRole('button', { name: '生成建议' }).click()
  await p.waitForSelector('.ai-assist-popper:visible .aa-row', { timeout: 8000 })
  h.check('字段级只列名称一项', (await rpop.locator('.aa-row').count()) === 1,
    await rpop.locator('.aa-row').count())
  h.check('字段级按 focus 请求', lastAsk && lastAsk.focus === 'name', lastAsk && lastAsk.focus)

  // ---- CSR 表单：先解析出身份，AI 只填有效期（CSR 本身不归 AI 管）
  await p.goto(h.A + '/#/certs')
  await p.waitForSelector('.el-tabs', { timeout: 20000 })
  await p.locator('.el-tabs__item', { hasText: 'CSR 签名' }).click()
  await p.waitForTimeout(400)
  await p.locator('.csr-item textarea').fill(CSR_PEM)
  await p.waitForSelector('.csr-hint', { timeout: 15000 })
  h.check('粘贴 CSR 后识别出身份', (await p.locator('.csr-hint').innerText()).includes('PILE-000200'),
    await p.locator('.csr-hint').innerText())
  await p.locator('.csr-foot .ai-dot').click()
  const cpop = p.locator('.ai-assist-popper:visible')
  await cpop.waitFor({ state: 'visible', timeout: 8000 })
  await p.waitForTimeout(400)
  h.check('CSR 表也有 10 条预设议题', (await cpop.locator('.aa-chips .el-button').count()) === 10,
    await cpop.locator('.aa-chips .el-button').count())
  await cpop.locator('.aa-chips .el-button').first().click()
  await p.waitForSelector('.ai-assist-popper:visible .aa-row', { timeout: 8000 })
  h.check('CSR 建议只动有效期', (await cpop.locator('.aa-row').count()) === 1,
    await cpop.locator('.aa-row').count())
  await cpop.getByRole('button', { name: '填入' }).click()
  await p.waitForTimeout(400)
  h.check('有效期已填入 365',
    (await p.locator('.csr-foot .el-input-number input').inputValue()) === '365',
    await p.locator('.csr-foot .el-input-number input').inputValue())

  h.check('无 JS 错误', errs.length === 0, errs)
  await b.close()
  h.finish()
})()

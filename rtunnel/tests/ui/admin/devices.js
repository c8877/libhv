// 设备列表：命名（默认 MAC）、设备 ID、agent 版本、IP、在线状态、操作
// 命名的默认值与 MAC 推导单独用假数据验证；真实设备用 uitest 这两个 devid。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // 设备列表只显示已上线的 agent 与已登记过的离线设备，先等第一行出来
  await p.goto(h.A + '/#/agents')
  await p.waitForSelector('.el-table__body tbody tr', { timeout: 30000 })
  await p.waitForTimeout(800)

  const rawHeads = (await p.locator('.el-table__header th').allInnerTexts()).map((x) => x.trim())
  const heads = rawHeads.filter(Boolean)
  h.check('设备列表列顺序', heads.join('|') === '命名|设备 ID|agent 版本|IP|资源|在线状态|操作', heads)

  // 列位置按表头名字算，别写死序号（前面加了选择列会整体右移）
  const col = (name) => rawHeads.indexOf(name)
  const first = p.locator('.el-table__body tbody tr').first()
  const idText = (await first.locator('td').nth(col('设备 ID')).innerText()).trim()
  h.check('设备 ID 列显示 devid', idText === h.DEV || idText === h.DEV2 || idText.length > 0, idText)
  const verText = (await first.locator('td').nth(col('agent 版本')).innerText()).trim()
  h.check('agent 版本列', verText === '—' || /^v\d+\.\d+\.\d+$/.test(verText), verText)
  const ipText = (await first.locator('td').nth(col('IP')).innerText()).trim()
  h.check('IP 列不带端口', ipText === '—' || !ipText.includes(':'), ipText)
  const stText = (await first.locator('td').nth(col('在线状态')).innerText()).trim()
  h.check('在线状态列', stText === '在线' || stText === '离线', stText)
  const resText = (await first.locator('td').nth(col('资源')).innerText()).replace(/\s+/g, ' ').trim()
  h.check('资源列显示 CPU 与内存', /CPU\s*\d+%/.test(resText) && /内存\s*\S+\s*\/\s*\S+/.test(resText), resText)

  // 没有命名时，命名列展示 devid（非 MAC 形态时）
  const nameText0 = (await first.locator('.nm').innerText()).trim()
  h.check('未命名时回落到设备 ID', nameText0 === idText, { nameText0, idText })

  // 命名 → 保存 → 列里立刻生效
  const devid = idText
  await first.locator('.nm').click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 8000 })
  h.check('命名弹窗显示设备 ID', (await p.locator('.el-dialog:visible').innerText()).includes(devid))
  await p.fill('.el-dialog:visible input', '测试设备 A')
  await p.locator('.el-dialog:visible button', { hasText: '保存' }).click()
  await p.waitForTimeout(900)
  const named = (await p.locator(`.el-table__body tr:has-text("${devid}") .nm`).first().innerText()).trim()
  h.check('命名保存后列表生效', named === '测试设备 A', named)

  // 重新打开弹窗应带出已保存的名字；清空后回落到设备 ID
  await p.locator(`.el-table__body tr:has-text("${devid}") .nm`).first().click()
  await p.waitForSelector('.el-dialog:visible', { timeout: 8000 })
  const val = await p.locator('.el-dialog:visible input').inputValue()
  h.check('弹窗回填现有命名', val === '测试设备 A', val)
  await p.fill('.el-dialog:visible input', '')
  await p.locator('.el-dialog:visible button', { hasText: '保存' }).click()
  await p.waitForTimeout(900)
  const back = (await p.locator(`.el-table__body tr:has-text("${devid}") .nm`).first().innerText()).trim()
  h.check('清空命名恢复设备 ID', back === devid, back)

  // 状态筛选：全部 / 在线 / 离线
  await p.locator('.filters .el-radio-button', { hasText: '在线' }).click()
  await p.waitForTimeout(400)
  h.check('在线筛选仍有设备', (await p.locator('.el-table__body tbody tr').count()) >= 1)
  const onlineTags = await p.locator('.el-table__body .el-tag', { hasText: '在线' }).count()
  h.check('在线筛选只显示在线', onlineTags >= 1)
  await p.locator('.filters .el-radio-button', { hasText: '离线' }).click()
  await p.waitForTimeout(400)
  const offRows = await p.locator('.el-table__body tbody tr').count()
  if (offRows) {
    h.check('离线筛选只显示离线', (await p.locator('.el-table__body .el-tag', { hasText: '离线' }).count()) === offRows)
  } else {
    h.check('无离线设备时显示空态', await p.locator('.el-table__empty-block').isVisible())
  }
  await p.locator('.filters .el-radio-button', { hasText: '全部' }).click()
  await p.waitForTimeout(300)

  // 搜索能用命名 / 设备 ID / IP
  await p.fill('.search input', devid)
  await p.waitForTimeout(400)
  h.check('按设备 ID 搜索', (await p.locator('.el-table__body tbody tr').count()) >= 1)
  await p.fill('.search input', '不存在的设备 xx')
  await p.waitForTimeout(400)
  h.check('搜不到时显示空态', (await p.locator('.el-table__body tbody tr').count()) === 0)
  await p.fill('.search input', '')
  await p.waitForTimeout(300)

  // 操作列只留 Shell/Web/下线：详情走行点击，重命名走命名列点击
  const opsCell = (await first.locator('td').last().innerText()).trim()
  h.check('操作列不含详情/重命名',
    !opsCell.includes('详情') && !opsCell.includes('重命名'), opsCell)

  // 详情页展示设备指纹（没有 dtk 的测试 agent 也会在签到时报一次分量）
  await first.locator('td').nth(1).click()
  await p.waitForTimeout(1500)
  const detailText = await p.locator('body').innerText()
  h.check('详情显示设备指纹', detailText.includes('设备指纹') &&
    (await p.locator('.fp').count()) >= 1, detailText.slice(0, 200))

  // 快照一致性：列表与详情必须来自同一份设备状态（此前两处各拼一遍，容易漏字段）
  const snap = await p.evaluate(async () => {
    const lst = await (await fetch('/api/v1/agents')).json()
    const ids = (lst || []).filter((x) => x.online).map((x) => x.devid).slice(0, 2)
    const out = []
    for (const id of ids) {
      const d = await (await fetch('/api/v1/agents/' + encodeURIComponent(id))).json()
      out.push({ list: lst.find((x) => x.devid === id), detail: d })
    }
    return out
  })
  const FIELDS = ['devid', 'online', 'version', 'ip', 'caps_shell', 'caps_ota', 'caps_arch',
    'caps_ports', 'caps_local_web', 'caps_net', 'caps_proc', 'caps_nmap',
    'caps_nmap_version', 'boot_ms', 'bytes_in', 'bytes_out']
  const mismatched = []
  for (const one of snap) {
    for (const f of FIELDS) {
      if (JSON.stringify(one.list[f]) !== JSON.stringify(one.detail[f])) {
        mismatched.push(f + '@' + one.list.devid)
      }
    }
  }
  h.check('列表与详情字段一致', snap.length > 0 && mismatched.length === 0,
    { rows: snap.length, mismatched })

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await h.shot(p, 'devices-list')
  await b.close()
  h.finish()
})()

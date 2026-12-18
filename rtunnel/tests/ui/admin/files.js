// 文件管理：列表视图排序、部署到设备对话框（el-dialog + el-form + 进度）。
const h = require('../lib/harness')

;(async () => {
  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  // ---- 设备页文件表排序 ----
  await h.openDevice(p, '文件')
  await p.waitForSelector('#viewToggle', { timeout: 25000 })
  await p.waitForTimeout(600)

  const toggle = p.locator('#viewToggle')
  for (let i = 0; i < 3; i++) {
    if (await p.locator('th[data-sort="size"]').count()) break
    await toggle.click()
    await p.waitForTimeout(600)
  }
  h.check('文件表格进入列表视图', (await p.locator('th[data-sort="size"]').count()) > 0)

  const names = () => p.locator('tbody tr td:nth-child(2)').allInnerTexts()
    .then((a) => a.map((x) => x.trim()).filter(Boolean))
  const clickHead = (key) => p.locator(`th[data-sort="${key}"]`).click()

  const n0 = await names()
  h.check('文件列表有数据', n0.length >= 2, n0)
  await clickHead('size')
  await p.waitForTimeout(600)
  const n1 = await names()
  h.check('点大小首次降序',
    n1[0] === 'b.txt' && n1.indexOf('a.txt') > n1.indexOf('b.txt'), n1)
  h.check('大小列显示降序箭头',
    (await p.locator('th[data-sort="size"]').innerText()).indexOf('▼') >= 0,
    await p.locator('th[data-sort="size"]').innerText())
  await clickHead('size')
  await p.waitForTimeout(600)
  const n2 = await names()
  h.check('再点大小升序', n2.indexOf('a.txt') >= 0 && n2.indexOf('a.txt') < n2.indexOf('b.txt'), n2)
  h.check('大小列显示升序箭头',
    (await p.locator('th[data-sort="size"]').innerText()).indexOf('▲') >= 0)
  await clickHead('name')
  await p.waitForTimeout(600)
  const n3 = await names()
  h.check('名称首次升序', n3.indexOf('a.txt') >= 0 && n3.indexOf('a.txt') < n3.indexOf('b.txt'), n3)

  // ---- Shift 范围选中：先勾第一行，再 Shift 勾第三行，中间行一起选中 ----
  const rowPaths = await p.locator('.fs-host tbody tr[data-path]').evaluateAll((els) =>
    els.map((el) => el.dataset.path))
  const boxes = p.locator('.fs-host tbody tr[data-path] input[type=checkbox]')
  h.check('文件列表有多行可范围选中', rowPaths.length >= 4, rowPaths)
  await boxes.nth(0).click()
  await p.waitForTimeout(250)
  await boxes.nth(2).click({ modifiers: ['Shift'] })
  await p.waitForTimeout(350)
  const selRange = await p.locator('.fs-host tbody tr.sel').evaluateAll((els) =>
    els.map((el) => el.dataset.path))
  h.check('Shift 范围选中包含首尾与中间行',
    selRange.length === 3 && rowPaths.slice(0, 3).every((x) => selRange.includes(x)),
    { rowPaths: rowPaths.slice(0, 4), selRange })
  await boxes.nth(2).click({ modifiers: ['Shift'] })
  await p.waitForTimeout(300)
  const selLeft = await p.locator('.fs-host tbody tr.sel').count()
  h.check('Shift 取消范围选中', selLeft === 0, selLeft)

  // ---- 只读查看器：Hex / 文本（Vue + Element 弹层，不再是独立脚本）
  await p.locator('tr[data-path="/a.txt"]').click({ button: 'right' })
  await p.waitForTimeout(400)
  await p.getByText('打开', { exact: true }).first().hover()
  await p.waitForTimeout(400)
  await p.getByText('HEX', { exact: true }).click()
  const fv = p.locator('.fv-dialog')
  await fv.waitFor({ state: 'visible', timeout: 10000 })
  await p.waitForTimeout(700)
  h.check('查看器用 el-dialog 且标题含文件名',
    (await fv.locator('.fv-name').innerText()).includes('a.txt'), await fv.innerText())
  const hexText = await fv.locator('.fv-hex').innerText()
  h.check('Hex 视图显示偏移与字节', hexText.includes('00000000') && hexText.includes('61 61 61'), hexText)
  h.check('Hex 工具栏是 Element 控件',
    (await fv.locator('.el-input').count()) === 1 &&
      (await fv.locator('.el-button').count()) >= 3)
  await fv.locator('.el-dialog__headerbtn').click()
  await p.waitForTimeout(500)
  h.check('关闭后查看器隐藏', (await p.locator('.fv-dialog:visible').count()) === 0)

  await p.locator('tr[data-path="/a.txt"]').click({ button: 'right' })
  await p.waitForTimeout(400)
  await p.getByText('打开', { exact: true }).first().hover()
  await p.waitForTimeout(400)
  await p.getByText('TXT', { exact: true }).click()
  await p.locator('.fv-dialog').waitFor({ state: 'visible', timeout: 10000 })
  await p.waitForTimeout(700)
  h.check('文本视图显示内容与换行开关',
    (await p.locator('.fv-txt').innerText()).includes('aaa') &&
      (await p.locator('.fv-dialog .el-switch').count()) >= 1)
  await p.locator('.fv-dialog .el-dialog__headerbtn').click()
  await p.waitForTimeout(500)

  // ---- 编辑器与 JSON 树查看（Vue + Element 弹层）----
  await p.locator('tr[data-path="/c.json"]').click({ button: 'right' })
  await p.waitForTimeout(400)
  await p.getByText('打开', { exact: true }).first().hover()
  await p.waitForTimeout(400)
  await p.getByText('编辑', { exact: true }).click()
  const edDlg = p.locator('.fs-editor-dialog')
  await edDlg.waitFor({ state: 'visible', timeout: 15000 })
  await p.waitForTimeout(1200)
  h.check('编辑器用 el-dialog 且挂载 CodeMirror',
    (await edDlg.count()) === 1 && (await p.locator('.fs-editor-dialog .cm-editor').count()) > 0)
  h.check('编辑器按钮是 Element', (await edDlg.locator('.el-button').count()) >= 3)
  await edDlg.locator('.el-button', { hasText: '树形' }).first().click()
  const jv = p.locator('.fs-json-dialog')
  await jv.waitFor({ state: 'visible', timeout: 10000 })
  await p.waitForTimeout(600)
  const jvText = await jv.innerText()
  h.check('JSON 树用 el-dialog 且展开节点',
    jvText.includes('"k"') && jvText.includes('2 项') && (await jv.locator('.el-button').count()) >= 4, jvText)
  await jv.locator('.el-button', { hasText: '源码' }).click()
  await edDlg.waitFor({ state: 'visible', timeout: 10000 })
  await p.waitForTimeout(800)
  h.check('JSON 查看可切回编辑器', (await edDlg.locator('.cm-editor').count()) > 0)
  await edDlg.locator('.el-dialog__headerbtn').click()
  await p.waitForTimeout(700)
  h.check('编辑器关闭', (await p.locator('.fs-editor-dialog:visible').count()) === 0)

  // ---- 仓库页部署到设备 ----
  await p.goto(h.A + '/#/files')
  await p.waitForSelector('tr[data-path="/a.txt"]', { timeout: 25000 })
  await p.waitForTimeout(600)
  await p.locator('tr[data-path="/a.txt"]').click({ button: 'right' })
  await p.waitForTimeout(400)
  await p.getByText('部署到设备…', { exact: true }).click()
  await p.waitForTimeout(800)

  const dlg = p.locator('.el-dialog', { hasText: '部署到设备' })
  h.check('部署用 el-dialog', (await dlg.count()) === 1)
  h.check('对话框含 el-form', (await dlg.locator('.el-form').count()) === 1)
  h.check('对话框含 el-select', (await dlg.locator('.el-select').count()) === 1)
  h.check('对话框含 el-checkbox', (await dlg.locator('.el-checkbox').count()) === 1)

  // 明确选第一台设备，避免默认值取决于设备上线顺序
  await dlg.locator('.el-select').click()
  await p.waitForTimeout(400)
  await p.locator('.el-select-dropdown:visible .el-select-dropdown__item')
    .filter({ hasText: new RegExp('^' + h.DEV + '$') }).first().click()
  await p.waitForTimeout(900)
  h.check('目标设备已选为 ' + h.DEV,
    (await dlg.locator('.el-select').innerText()).trim().startsWith(h.DEV),
    await dlg.locator('.el-select').innerText())
  h.check('能力标签显示可写', (await dlg.innerText()).indexOf('可写') >= 0, await dlg.innerText())

  const pathInput = dlg.locator('.el-form-item', { hasText: '目标路径' }).locator('input')
  await pathInput.fill('/deployed.txt')
  await dlg.getByRole('button', { name: '部署', exact: true }).click()
  await p.waitForTimeout(2000)
  h.check('部署后对话框关闭', (await dlg.count()) === 0 || !(await dlg.isVisible()))

  // 回到设备文件列表确认落盘（目标设备是 uitest，不是仓库）
  await h.openDevice(p, '文件', h.DEV)
  await p.waitForSelector('#viewToggle', { timeout: 25000 })
  await p.waitForTimeout(1200)
  for (let i = 0; i < 3; i++) {
    if (await p.locator('tr[data-path="/deployed.txt"]').count()) break
    await p.locator('#viewToggle').click()
    await p.waitForTimeout(700)
  }
  h.check('设备文件列表出现 deployed.txt',
    (await p.locator('tr[data-path="/deployed.txt"]').count()) === 1)

  // ---- 新建文件夹：prompt 走 ElMessageBox，确认后仍在当前目录创建 ----
  await p.locator('.fs-host .tablewrap').evaluate((el) => {
    const r = el.getBoundingClientRect()
    el.dispatchEvent(new MouseEvent('contextmenu', {
      bubbles: true, cancelable: true, button: 2, clientX: r.left + 40, clientY: r.bottom - 4,
    }))
  })
  await p.waitForTimeout(400)
  await p.locator('#rowmenu button', { hasText: '新建文件夹' }).click()
  const mb = p.locator('.el-message-box')
  await mb.waitFor({ state: 'visible', timeout: 8000 })
  h.check('新建文件夹用 ElMessageBox', (await mb.locator('.el-button').count()) >= 2)
  await mb.locator('input').fill('promptdir')
  await mb.locator('.el-button--primary').click()
  await p.waitForTimeout(1200)
  h.check('ElMessageBox 输入后创建目录', (await p.locator('tr[data-path="/promptdir"]').count()) === 1)

  // ---- 重命名：输入框走 ElMessageBox.prompt，含非法字符时不关闭 ----
  await p.locator('tr[data-path="/promptdir"]').click({ button: 'right' })
  await p.waitForTimeout(400)
  await p.locator('#rowmenu button', { hasText: '重命名' }).click()
  const rmb = p.locator('.el-message-box')
  await rmb.waitFor({ state: 'visible', timeout: 8000 })
  h.check('重命名用 ElMessageBox 且带原名称',
    (await rmb.locator('input').inputValue()) === 'promptdir')
  await rmb.locator('input').fill('bad/name')
  await rmb.locator('.el-button--primary').click()
  await p.waitForTimeout(400)
  h.check('非法名称被 ElMessageBox 拦住',
    (await rmb.count()) === 1 && (await rmb.innerText()).includes('不能包含'))
  await rmb.locator('input').fill('renameddir')
  await rmb.locator('.el-button--primary').click()
  await p.waitForTimeout(1200)
  h.check('重命名后列表更新',
    (await p.locator('tr[data-path="/renameddir"]').count()) === 1 &&
      (await p.locator('tr[data-path="/promptdir"]').count()) === 0)

  // ---- 删除：确认框走 ElMessageBox.confirm ----
  await p.locator('tr[data-path="/renameddir"]').click({ button: 'right' })
  await p.waitForTimeout(400)
  await p.locator('#rowmenu button', { hasText: '删除' }).click()
  const cmb = p.locator('.el-message-box')
  await cmb.waitFor({ state: 'visible', timeout: 8000 })
  h.check('删除确认用 ElMessageBox 且含目录名',
    (await cmb.innerText()).includes('renameddir') && (await cmb.innerText()).includes('删除'))
  await cmb.locator('.el-button--primary').click()
  await p.waitForTimeout(1200)
  h.check('确认后删除已创建的目录', (await p.locator('tr[data-path="/renameddir"]').count()) === 0)

  // 取消路径
  await p.goto(h.A + '/#/files')
  await p.waitForSelector('tr[data-path="/a.txt"]', { timeout: 25000 })
  await p.waitForTimeout(600)
  await p.locator('tr[data-path="/a.txt"]').click({ button: 'right' })
  await p.waitForTimeout(400)
  await p.getByText('部署到设备…', { exact: true }).click()
  await p.waitForTimeout(500)
  await dlg.getByRole('button', { name: '取消', exact: true }).click()
  await p.waitForTimeout(600)
  h.check('取消关闭对话框', !(await dlg.isVisible().catch(() => false)))

  h.check('无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish()
})()

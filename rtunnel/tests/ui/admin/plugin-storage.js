// 存储插件：文件管理（层级树/新建/打开/属性/移动/递归删除/右键菜单）+ 统计分组。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')

const esc = (s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')

;(async () => {
  const uiDir = path.join(h.T, 'ui-files')
  fs.mkdirSync(uiDir, { recursive: true })
  fs.writeFileSync(path.join(uiDir, 'seed.log'), 'alpha line\nbeta line\n')
  fs.writeFileSync(path.join(uiDir, 'big.log'), 'A'.repeat(68000) + '\nTAILMARK-END\n')

  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)

  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=plugins&plugin=sysinfo-storage',
    { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.plg-plugins', { timeout: 30000 })
  await p.locator('#tab-sysinfo-storage').click()
  await p.waitForSelector('.plg-card', { timeout: 20000 })
  await p.waitForTimeout(1200)

  // 分组：文件（默认）+ 统计
  const cats = (await p.locator('.plg-cats .el-segmented__item').allInnerTexts()).map((x) => x.trim())
  h.check('存储分为文件/统计两组', cats.join(',') === '文件,统计', cats)
  const firstTitle = (await p.locator('.plg-cards > .plg-card .plg-card-t').first().innerText()).trim()
  h.check('首屏第一张卡是挂载点', firstTitle === '挂载点', firstTitle)

  // 挂载点容量表
  const mountCard = p.locator('.plg-card').filter({ hasText: '总量' }).first()
  await mountCard.locator('.plg-table tbody tr').first().waitFor({ timeout: 15000 })
  const rows = await mountCard.locator('.plg-table tbody tr').count()
  h.check('挂载点表有行', rows > 0, rows)
  const head = (await mountCard.locator('.plg-table thead').innerText()).replace(/\s+/g, ' ')
  h.check('挂载点表有容量与使用率列', /总量/.test(head) && /已用/.test(head) && /使用率/.test(head), head)
  h.check('使用率列是进度条', (await mountCard.locator('.plg-table .el-progress').count()) > 0, '')
  const usageTexts = (await mountCard.locator('.plg-table .el-progress__text').allInnerTexts())
    .map((x) => x.trim()).filter(Boolean)
  h.check('使用率列显示百分比文字', usageTexts.length > 0 && usageTexts.every((x) => /%$/.test(x)), usageTexts)
  h.check('使用率列不显示异常状态图标', (await mountCard.locator('.plg-table .el-progress__text svg').count()) === 0, '')
  h.check('挂载点表默认选中一行', (await mountCard.locator('.plg-table tbody tr.plg-row-sel').count()) === 1, '')
  await h.shot(p, 'storage-mounts')

  // 文件管理卡片：不再显示挂载点下拉/上一级/工具条，操作收进右键菜单
  const treeCard = p.locator('.plg-card').filter({ has: p.locator('.ft-root') }).first()
  await treeCard.locator('.ft-root').waitFor({ timeout: 15000 })
  h.check('文件管理已移除挂载点下拉、上一级按钮和工具条',
    (await treeCard.locator('.ft-bar').count()) === 0 &&
    (await treeCard.locator('.plg-filter').count()) === 0 &&
    (await treeCard.locator('.ft-crumb-row button', { hasText: '上一级' }).count()) === 0, '')
  const openDirMenu = async () => {
    const wrap = treeCard.locator('.ft-tree-wrap')
    const box = await wrap.boundingBox()
    await wrap.click({ button: 'right', position: {
      x: Math.max(1, Math.round((box.width || 320) - 12)),
      y: 10,
    } })
    await p.waitForTimeout(350)
    return p.locator('.el-dropdown-menu:visible')
  }
  await h.shot(p, 'storage-files-root')

  // 跳到测试目录
  await treeCard.locator('.ft-jump input').fill(uiDir)
  await treeCard.locator('.ft-jump input').press('Enter')
  await treeCard.locator('.ft-crumb-cur').filter({ hasText: path.basename(uiDir) }).waitFor({ timeout: 15000 })
  const crumbItems = (await treeCard.locator('.ft-crumbs .el-breadcrumb__inner').allInnerTexts())
    .map((x) => x.trim())
  h.check('面包屑从根目录 / 开始', crumbItems.length >= 2 && crumbItems[0] === '/', crumbItems)
  h.check('面包屑根目录项可点击', (await treeCard.locator('.ft-crumbs .el-link', { hasText: /^\/$/ }).count()) >= 1, '')
  const crumbText = (await treeCard.locator('.ft-crumbs').innerText()).replace(/\s+/g, ' ').trim()
  h.check('面包屑根目录只有一个斜杠', crumbText.startsWith('/') && !crumbText.includes('/ /'), crumbText)
  const rowOf = (name) => treeCard.locator('.ft-table tbody tr.el-table__row').filter({
    has: p.locator('.ft-name', { hasText: new RegExp('^' + esc(name) + '$') }),
  }).first()
  await rowOf('seed.log').waitFor({ timeout: 15000 })
  h.check('层级树列出目录内容', (await rowOf('big.log').count()) === 1, '')

  // 文件列表用 el-table 渲染：表头、列排序、多选列与操作列
  const tableHead = (await treeCard.locator('.ft-table thead').innerText()).replace(/\s+/g, ' ')
  h.check('文件表有 el-table 表头', ['名称', '类型', '大小', '修改时间', '操作']
    .every((t) => tableHead.includes(t)), tableHead)
  h.check('文件表有勾选列', (await treeCard.locator('.ft-table thead .el-checkbox').count()) >= 1, '')
  const firstName = async () => (await treeCard.locator('.ft-table tbody tr.el-table__row').first()
    .locator('.ft-name').innerText()).trim()
  const sizeHead = treeCard.locator('.ft-table thead th').filter({ hasText: '大小' }).first()
  h.check('默认按占用空间从大到小排序', await firstName() === 'big.log', await firstName())
  await sizeHead.click()
  await p.waitForTimeout(350)
  const sizeAsc = await firstName()
  await sizeHead.click()
  await p.waitForTimeout(350)
  const sizeDesc = await firstName()
  h.check('点击表头可按列排序', sizeAsc === 'seed.log' && sizeDesc === 'big.log',
    { asc: sizeAsc, desc: sizeDesc })
  const rowOps = (await rowOf('seed.log').locator('.ft-ops').innerText()).replace(/\s+/g, ' ')
  h.check('每行有操作列（打开/属性/更多）', rowOps.includes('打开') && rowOps.includes('属性') &&
    rowOps.includes('更多'), rowOps)
  await h.shot(p, 'storage-files-table')

  // 空白处右键菜单：刷新/全展开/全收起/新建
  let dirCtx = await openDirMenu()
  const emptyMenu = (await dirCtx.locator('.el-dropdown-menu__item').allInnerTexts()).map((x) => x.trim())
  h.check('右键空白处菜单有刷新/上一级/全展开/全收起/新建', ['刷新', '上一级', '全展开', '全收起', '新建文件', '新建目录']
    .every((t) => emptyMenu.includes(t)), emptyMenu)
  await p.keyboard.press('Escape')
  await p.locator('.el-dropdown-menu:visible').first().waitFor({ state: 'hidden', timeout: 2000 }).catch(() => {})
  await p.waitForTimeout(150)

  // 新建目录 / 新建文件（空白处右键菜单）
  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '新建目录' }).click()
  const nameDlg = p.locator('.el-dialog:visible').filter({ hasText: '新建目录' }).first()
  await nameDlg.locator('input').first().fill('dirA')
  await nameDlg.locator('button', { hasText: '创建目录' }).click()
  await p.waitForTimeout(1000)
  await rowOf('dirA').waitFor({ timeout: 15000 })

  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '新建目录' }).click()
  await p.locator('.el-dialog:visible input').first().fill('dirB')
  await p.locator('.el-dialog:visible button', { hasText: '创建目录' }).click()
  await p.waitForTimeout(900)
  await rowOf('dirB').waitFor({ timeout: 15000 })

  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '新建文件' }).click()
  const fileDlg = p.locator('.el-dialog:visible').filter({ hasText: '新建文件' }).first()
  await fileDlg.locator('input').first().fill('note.txt')
  await fileDlg.locator('button', { hasText: '创建文件' }).click()
  await p.waitForTimeout(1000)
  await rowOf('note.txt').waitFor({ timeout: 15000 })
  h.check('UI 新建目录与文件', fs.existsSync(path.join(uiDir, 'dirA')) &&
    fs.existsSync(path.join(uiDir, 'dirB')) && fs.existsSync(path.join(uiDir, 'note.txt')), '')

  // 右键菜单：目录，且菜单贴着鼠标指针弹出
  const dirBox = await rowOf('dirA').locator('.ft-node').boundingBox()
  const dirX = Math.round(dirBox.x + 36)
  const dirY = Math.round(dirBox.y + 12)
  await p.mouse.click(dirX, dirY, { button: 'right' })
  await p.waitForTimeout(400)
  const menus = p.locator('.el-dropdown-menu:visible')
  h.check('右键只弹出一个菜单', (await menus.count()) === 1, await menus.count())
  const dirPop = await menus.boundingBox()
  const nearPointer = (box, x, y) => !!box && Math.abs(box.x - x) <= 24 &&
    (Math.abs(box.y - y) <= 24 || Math.abs(box.y + box.height - y) <= 24)
  h.check('右键菜单在指针位置弹出', nearPointer(dirPop, dirX, dirY),
    { click: [dirX, dirY], menu: dirPop && [Math.round(dirPop.x), Math.round(dirPop.y), Math.round(dirPop.height)] })
  const dirMenu = (await menus.locator('.el-dropdown-menu__item').allInnerTexts())
    .map((x) => x.trim())
  h.check('目录右键菜单完整', ['打开（进入）', '展开 / 收起', '统计空间占用', '新建文件', '新建目录', '属性', '复制路径', '移动到…',
    '删除目录（递归）'].every((t) => dirMenu.includes(t)), dirMenu)

  // 菜单未关时再触发另一个节点的右键事件：旧菜单替换为新菜单，不叠出多份
  // （菜单会盖住下方行，用合成 contextmenu 事件直接打在目标节点上）
  const targetNode = rowOf('note.txt').locator('.ft-node')
  const nb = await targetNode.boundingBox()
  const other = { x: Math.round(nb.x + 60), y: Math.round(nb.y + 12) }
  await targetNode.evaluate((el, pt) => {
    el.dispatchEvent(new MouseEvent('contextmenu', {
      bubbles: true, cancelable: true, button: 2, buttons: 2,
      clientX: pt.x, clientY: pt.y,
    }))
  }, other)
  await p.waitForTimeout(400)
  h.check('再次右键仍只有一个菜单', (await menus.count()) === 1, await menus.count())
  const fileMenu = (await menus.locator('.el-dropdown-menu__item').allInnerTexts())
    .map((x) => x.trim())
  h.check('再次右键替换为新节点菜单', fileMenu.includes('以 HEX 打开') &&
    !fileMenu.includes('打开（进入）'), fileMenu)
  const notePop = await menus.boundingBox()
  h.check('新右键菜单位置跟随指针', nearPointer(notePop, other.x, other.y),
    { click: [other.x, other.y], menu: notePop && [Math.round(notePop.x), Math.round(notePop.y), Math.round(notePop.height)] })

  await p.keyboard.press('Escape')
  await menus.first().waitFor({ state: 'hidden', timeout: 2000 }).catch(() => {})
  h.check('Escape 关闭右键菜单', (await menus.count()) === 0, await menus.count())

  // 右键菜单「打开（进入）」→ 进入目录并列出内容
  await rowOf('dirA').locator('.ft-node').click({ button: 'right' })
  await p.waitForTimeout(300)
  await p.locator('.el-dropdown-menu:visible .el-dropdown-menu__item', { hasText: '打开（进入）' }).click()
  await p.waitForTimeout(1000)
  h.check('打开目录进入并列出内容', (await treeCard.locator('.ft-crumb-cur').innerText()).trim() === 'dirA' &&
    (await treeCard.locator('.ft-table').innerText()).includes('目录为空'), '')

  // 空白处右键「上一级」回到父目录，再点面包屑外的路径回到 dirA 继续
  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '上一级' }).click()
  await treeCard.locator('.ft-crumb-cur').filter({ hasText: path.basename(uiDir) }).waitFor({ timeout: 15000 })
  await rowOf('dirA').waitFor({ timeout: 15000 })
  await rowOf('dirA').locator('.ft-ops button', { hasText: '打开' }).click()
  await treeCard.locator('.ft-crumb-cur').filter({ hasText: 'dirA' }).waitFor({ timeout: 15000 })

  // 在 dirA 里创建子目录 sub 与文件，再通过面包屑返回
  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '新建目录' }).click()
  await p.locator('.el-dialog:visible input').first().fill('sub')
  await p.locator('.el-dialog:visible button', { hasText: '创建目录' }).click()
  await p.waitForTimeout(900)
  await rowOf('sub').waitFor({ timeout: 15000 })
  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '新建文件' }).click()
  await p.locator('.el-dialog:visible input').first().fill('deep.txt')
  await p.locator('.el-dialog:visible button', { hasText: '创建文件' }).click()
  await p.waitForTimeout(900)
  await rowOf('deep.txt').waitFor({ timeout: 15000 })
  await treeCard.locator('.ft-crumbs .el-link', { hasText: path.basename(uiDir) }).first().click()
  await treeCard.locator('.ft-crumb-cur').filter({ hasText: path.basename(uiDir) }).waitFor({ timeout: 15000 })
  await rowOf('dirA').waitFor({ timeout: 15000 })

  // 层级展开 / 全收起 / 全展开
  await rowOf('dirA').locator('.el-table__expand-icon').click()
  await p.waitForTimeout(800)
  await rowOf('sub').waitFor({ timeout: 15000 })
  await rowOf('sub').locator('.el-table__expand-icon').click()
  await p.waitForTimeout(800)
  await rowOf('deep.txt').waitFor({ timeout: 15000 })
  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '全收起' }).click()
  await p.waitForTimeout(400)
  h.check('全收起隐藏子节点', !(await rowOf('sub').isVisible().catch(() => false)) &&
    !(await rowOf('deep.txt').isVisible().catch(() => false)), '')
  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '全展开' }).click()
  await p.waitForTimeout(1500)
  h.check('全展开恢复子节点', await rowOf('sub').isVisible() &&
    await rowOf('deep.txt').isVisible().catch(() => false), '')

  // 目录选中级联：已展开目录勾选后自动全选下级；取消某个下级时同步取消祖先
  const isChecked = async (name) => (await rowOf(name).locator('.el-checkbox__input.is-checked').count()) > 0
  await rowOf('dirA').locator('.el-checkbox').click()
  await p.waitForTimeout(450)
  const cascadeAll = { dirA: await isChecked('dirA'), sub: await isChecked('sub'), deep: await isChecked('deep.txt') }
  h.check('选中已展开目录级联全选下级', cascadeAll.dirA && cascadeAll.sub && cascadeAll.deep, cascadeAll)
  const cascadeTag = (await treeCard.locator('.ft-selbar .el-tag').innerText()).trim()
  h.check('级联选中后计数包含下级', cascadeTag === '已选 3 项', cascadeTag)
  // 批量统计应识别选中的下级目录：dirA 与 sub 两个目录都要计入
  const cascadeBatch = treeCard.locator('.ft-selbar button', { hasText: '统计占用' })
  const cascadeBatchLabel = (await cascadeBatch.innerText()).replace(/\s+/g, ' ').trim()
  h.check('批量统计计数包含选中的下级目录', cascadeBatchLabel.includes('(2)'), cascadeBatchLabel)
  await rowOf('deep.txt').locator('.el-checkbox').click()
  await p.waitForTimeout(400)
  const afterUncheck = { dirA: await isChecked('dirA'), sub: await isChecked('sub'), deep: await isChecked('deep.txt') }
  h.check('取消下级同步取消祖先目录（兄弟项保持选中）', !afterUncheck.dirA && afterUncheck.sub &&
    !afterUncheck.deep, afterUncheck)

  // 折叠状态下勾选目录再展开：已缓存的下级级联选中，展开后仍保持全选
  dirCtx = await openDirMenu()
  await dirCtx.locator('.el-dropdown-menu__item', { hasText: '全收起' }).click()
  await p.waitForTimeout(450)
  await rowOf('dirA').locator('.el-checkbox').click()
  await p.waitForTimeout(400)
  h.check('折叠目录勾选级联已缓存下级',
    (await treeCard.locator('.ft-selbar .el-tag').innerText()).trim() === '已选 3 项',
    await treeCard.locator('.ft-selbar .el-tag').innerText())
  await rowOf('dirA').locator('.el-table__expand-icon').click()
  await p.waitForTimeout(1000)
  await rowOf('sub').waitFor({ timeout: 15000 })
  await rowOf('deep.txt').waitFor({ timeout: 15000 })
  const expandedCascade = { dirA: await isChecked('dirA'), sub: await isChecked('sub'), deep: await isChecked('deep.txt') }
  h.check('展开已选目录自动全选下级', expandedCascade.dirA && expandedCascade.sub && expandedCascade.deep, expandedCascade)

  // 目录默认不自动统计空间占用；点大小列「统计」后才递归统计（du 口径）
  await p.waitForTimeout(600)
  h.check('目录默认不自动统计空间占用', (await rowOf('dirA').locator('.ft-size').count()) === 0 &&
    (await rowOf('dirA').locator('button', { hasText: '统计' }).count()) === 1, '')
  await rowOf('dirA').locator('button', { hasText: '统计' }).click()
  let dirSizeText = ''
  for (let i = 0; i < 30; i++) {
    dirSizeText = (await rowOf('dirA').locator('.ft-size').innerText().catch(() => '')).trim()
    if (dirSizeText && /B|KB|MB|GB/.test(dirSizeText)) break
    await p.waitForTimeout(200)
  }
  h.check('点击统计后目录行显示空间占用', !!dirSizeText && /B|KB|MB|GB/.test(dirSizeText), dirSizeText)
  // 批量统计应回填级联选中的下级目录 sub（保持 dirA+sub 选中状态）
  await cascadeBatch.click()
  let cascadeSubSize = ''
  for (let i = 0; i < 30; i++) {
    cascadeSubSize = (await rowOf('sub').locator('.ft-size').innerText().catch(() => '')).trim()
    if (cascadeSubSize && /B|KB|MB|GB/.test(cascadeSubSize)) break
    await p.waitForTimeout(200)
  }
  h.check('批量统计回填选中的下级目录', !!cascadeSubSize && /B|KB|MB|GB/.test(cascadeSubSize), cascadeSubSize)
  await treeCard.locator('.ft-selbar button', { hasText: '清空选择' }).click()
  await p.waitForTimeout(350)
  await h.shot(p, 'storage-files-tree')

  // 打开文件：文本 / HEX / 尾部（右键菜单）
  const openViaMenu = async (name, cmd) => {
    await rowOf(name).locator('.ft-node').click({ button: 'right' })
    await p.waitForTimeout(300)
    await p.locator('.el-dropdown-menu:visible .el-dropdown-menu__item', { hasText: cmd }).click()
    await p.locator('.ft-viewer-drawer .ft-viewer').waitFor({ timeout: 15000 })
    await p.waitForTimeout(900)
  }
  await openViaMenu('seed.log', '打开（文本）')
  let pre = (await p.locator('.ft-viewer-drawer .ft-viewer-pre').innerText()).trim()
  h.check('文本打开显示内容', pre.includes('alpha line') && pre.includes('beta line'), pre.slice(0, 60))
  await p.locator('.ft-viewer-drawer .el-segmented__item', { hasText: 'HEX' }).click()
  await p.waitForTimeout(900)
  pre = (await p.locator('.ft-viewer-drawer .ft-viewer-pre').innerText()).trim()
  h.check('HEX 打开显示十六进制', /00000000/.test(pre) && /61 6C 70 68 61/.test(pre.toUpperCase()), pre.slice(0, 80))
  await p.locator('.ft-viewer-drawer .el-drawer__close-btn').click().catch(() => p.keyboard.press('Escape'))
  await p.waitForTimeout(500)

  await openViaMenu('big.log', '以尾部打开')
  const tailMeta = (await p.locator('.ft-viewer-drawer .ft-viewer-meta').innerText()).replace(/\s+/g, ' ')
  const tailEnd = await p.locator('.ft-viewer-drawer .ft-viewer-pre')
    .evaluate((el) => (el.textContent || '').slice(-40))
  h.check('尾部打开显示末尾并标记截断', tailMeta.includes('仅显示文件末尾') &&
    tailEnd.includes('TAILMARK-END'), { tailMeta, tailEnd })
  await p.locator('.ft-viewer-drawer .el-drawer__close-btn').click().catch(() => p.keyboard.press('Escape'))
  await p.waitForTimeout(500)

  // 属性信息卡（行操作列「属性」）
  await rowOf('seed.log').locator('.ft-ops button', { hasText: '属性' }).click()
  await p.locator('.ft-attr-drawer .ft-attr').waitFor({ timeout: 15000 })
  await p.waitForTimeout(700)
  const attrLabels = (await p.locator('.ft-attr-drawer .el-descriptions__label').allInnerTexts())
    .map((x) => x.trim())
  const attrText = (await p.locator('.ft-attr-drawer .ft-attr').innerText()).replace(/\s+/g, ' ')
  h.check('属性卡展示完整 stat', ['路径', '大小', '权限', '所有者', 'inode', '修改时间', '访问时间', '状态变更']
    .every((t) => attrLabels.includes(t)), attrLabels)
  h.check('属性卡包含路径与大小', attrText.includes(path.join(uiDir, 'seed.log')) &&
    attrText.includes('21 字节'), attrText.slice(0, 120))
  await p.locator('.ft-attr-drawer .el-drawer__close-btn').click().catch(() => p.keyboard.press('Escape'))
  await p.waitForTimeout(500)

  // 目录属性卡：默认「未统计」，点「开始统计」后才递归统计
  await rowOf('dirA').locator('.ft-ops button', { hasText: '属性' }).click()
  await p.locator('.ft-attr-drawer .ft-attr').waitFor({ timeout: 15000 })
  await p.waitForTimeout(700)
  const dirAttrBefore = (await p.locator('.ft-attr-drawer .ft-attr').innerText()).replace(/\s+/g, ' ')
  h.check('目录属性卡默认未统计', dirAttrBefore.includes('未统计') &&
    (await p.locator('.ft-attr-drawer button', { hasText: '开始统计' }).count()) >= 1,
    dirAttrBefore.slice(0, 140))
  await p.locator('.ft-attr-drawer button', { hasText: '开始统计' }).first().click()
  let dirAttrText = ''
  let dirAttrLabels = []
  for (let i = 0; i < 30; i++) {
    dirAttrLabels = (await p.locator('.ft-attr-drawer .el-descriptions__label').allInnerTexts())
      .map((x) => x.trim())
    dirAttrText = (await p.locator('.ft-attr-drawer .ft-attr').innerText()).replace(/\s+/g, ' ')
    if (dirAttrLabels.includes('包含内容')) break
    await p.waitForTimeout(200)
  }
  h.check('目录属性卡按需统计后展示空间占用', dirAttrLabels.includes('目录空间占用') &&
    dirAttrLabels.includes('包含内容') && /包含内容.*文件 \d+ 个 · 目录 \d+ 个/.test(dirAttrText),
    { dirAttrLabels, dirAttrText: dirAttrText.slice(0, 160) })
  await p.locator('.ft-attr-drawer .el-drawer__close-btn').click().catch(() => p.keyboard.press('Escape'))
  await p.waitForTimeout(500)

  // 批量选中 → 批量操作条/右键空白处菜单移动到 dirA
  await rowOf('note.txt').locator('.el-checkbox').click()
  await p.waitForTimeout(300)
  h.check('勾选后显示已选标签', (await treeCard.locator('.ft-foot').innerText()).includes('已选 1 项'), '')
  const selbar = (await treeCard.locator('.ft-selbar').innerText()).replace(/\s+/g, ' ')
  h.check('勾选后出现批量操作条', selbar.includes('已选 1 项') && selbar.includes('移动到') &&
    selbar.includes('删除'), selbar)
  await rowOf('dirA').locator('.el-checkbox').click()
  await p.waitForTimeout(450)
  // dirA 已展开，勾选目录会级联选中其下 sub 与 deep.txt：note.txt + dirA + sub + deep.txt
  h.check('可同时勾选多项', (await treeCard.locator('.ft-foot').innerText()).includes('已选 4 项'), '')
  await rowOf('dirA').locator('.el-checkbox').click()
  await p.waitForTimeout(300)
  dirCtx = await openDirMenu()
  const selMenu = (await dirCtx.locator('.el-dropdown-menu__item').allInnerTexts()).map((x) => x.trim())
  h.check('勾选后空白菜单出现批量移动/删除', selMenu.some((t) => t.includes('移动选中项')) &&
    selMenu.some((t) => t.includes('删除选中项')), selMenu)
  await p.keyboard.press('Escape')
  await p.waitForTimeout(250)
  await treeCard.locator('.ft-selbar button', { hasText: '移动到' }).click()
  const moveDlg = p.locator('.el-dialog:visible').filter({ hasText: '移动到' }).first()
  await moveDlg.locator('input').first().fill(path.join(uiDir, 'dirA'))
  await moveDlg.locator('button', { hasText: '移动' }).click()
  await p.waitForTimeout(1200)
  h.check('移动文件到目标目录', fs.existsSync(path.join(uiDir, 'dirA', 'note.txt')) &&
    !fs.existsSync(path.join(uiDir, 'note.txt')), '')

  // Shift 范围多选：首行复选框 + Shift 点击末行，选中中间所有可见行
  const visibleRows = treeCard.locator('.ft-table tbody tr.el-table__row')
  const rowCount = await visibleRows.count()
  await visibleRows.first().locator('.el-checkbox').click()
  await visibleRows.last().locator('.el-checkbox').click({ modifiers: ['Shift'] })
  await p.waitForTimeout(400)
  const selTag = (await treeCard.locator('.ft-selbar .el-tag').innerText()).trim()
  h.check('Shift 点击可范围多选', rowCount >= 3 && selTag === '已选 ' + rowCount + ' 项',
    { rowCount, selTag })
  await treeCard.locator('.ft-selbar button', { hasText: '清空选择' }).click()
  await p.waitForTimeout(300)

  // 勾选两个目录 → 批量统计空间占用
  await rowOf('dirA').locator('.el-checkbox').click()
  await rowOf('dirB').locator('.el-checkbox').click()
  await p.waitForTimeout(350)
  const batchBtn = treeCard.locator('.ft-selbar button', { hasText: '统计占用' })
  const batchLabel = (await batchBtn.innerText()).replace(/\s+/g, ' ').trim()
  h.check('选中目录后出现批量统计占用', batchLabel.includes('(2)'), batchLabel)
  await batchBtn.click()
  let sizeB = ''
  for (let i = 0; i < 30; i++) {
    sizeB = (await rowOf('dirB').locator('.ft-size').innerText().catch(() => '')).trim()
    if (sizeB && /B|KB|MB|GB/.test(sizeB)) break
    await p.waitForTimeout(200)
  }
  h.check('批量统计后目录显示空间占用', !!sizeB && /B|KB|MB|GB/.test(sizeB), sizeB)
  await treeCard.locator('.ft-selbar button', { hasText: '清空选择' }).click()
  await p.waitForTimeout(300)

  // 递归删除目录（含 sub/deep.txt 与 note.txt）：通过批量操作条删除
  await rowOf('dirA').locator('.el-checkbox').click()
  await p.waitForTimeout(400)
  await treeCard.locator('.ft-selbar button', { hasText: '删除' }).click()
  const confirm = p.locator('.el-message-box:visible').first()
  await confirm.waitFor({ timeout: 8000 })
  const confirmText = (await confirm.innerText()).replace(/\s+/g, ' ')
  h.check('递归删除确认写明目录', /递归删除/.test(confirmText) && /dirA/.test(confirmText), confirmText.slice(0, 140))
  await confirm.locator('button', { hasText: '删除' }).click()
  await p.waitForTimeout(1400)
  h.check('删除目录及其子孙', !fs.existsSync(path.join(uiDir, 'dirA')) &&
    !fs.existsSync(path.join(uiDir, 'dirA', 'sub')) && !fs.existsSync(path.join(uiDir, 'dirA', 'note.txt')), '')
  h.check('删除后树中不再出现该目录', (await rowOf('dirA').count()) === 0, '')

  // 统计分组：目录占用保持按需扫描
  await p.locator('.plg-cats .el-segmented__item', { hasText: '统计' }).first().click()
  await p.waitForTimeout(900)
  const statTree = p.locator('.plg-card').filter({ has: p.locator('.plg-tree-bar') }).first()
  h.check('统计页有目录树未扫描状态', (await statTree.count()) === 1 &&
    (await statTree.locator('button', { hasText: '开始扫描' }).count()) > 0 &&
    (await statTree.locator('.plg-filter').count()) === 1, '')
  const statTitles = (await p.locator('.plg-cards > .plg-card .plg-card-t').allInnerTexts()).map((x) => x.trim())
  h.check('统计口径说明在最后', statTitles[statTitles.length - 1] === '统计口径', statTitles.join(','))
  await h.shot(p, 'storage-tree-idle')

  // 大目录分页：第二页全选统计占用后停留在第二页，并按占用从大到小排序
  const manyDir = path.join(uiDir, 'many')
  fs.mkdirSync(manyDir, { recursive: true })
  for (let i = 1; i <= 12; i++) {
    const name = 'm' + String(i).padStart(2, '0')
    fs.mkdirSync(path.join(manyDir, name), { recursive: true })
    // 跨度要大于文件系统块粒度（4KB），否则多个目录占用相同会按名称排
    fs.writeFileSync(path.join(manyDir, name, 'f.bin'), Buffer.alloc(i * 16384, 65))
  }
  // 返回文件分组继续操作
  await p.locator('.plg-cats .el-segmented__item', { hasText: '文件' }).first().click()
  await p.waitForTimeout(800)
  await treeCard.locator('.ft-jump input').fill(manyDir)
  await treeCard.locator('.ft-jump input').press('Enter')
  await treeCard.locator('.ft-crumb-cur').filter({ hasText: 'many' }).waitFor({ timeout: 15000 })
  await treeCard.locator('.ft-table tbody tr.el-table__row').first().waitFor({ timeout: 15000 })
  h.check('大目录超过一页显示分页', (await treeCard.locator('.ft-pager .el-pager li').count()) >= 2, '')
  await treeCard.locator('.ft-pager .el-pager li.number').filter({ hasText: /^\s*2\s*$/ }).click()
  await p.waitForTimeout(400)
  h.check('翻到第二页', (await treeCard.locator('.ft-pager .el-pager li.is-active').innerText()).trim() === '2', '')
  await treeCard.locator('.ft-table thead .el-checkbox').click()
  await p.waitForTimeout(350)
  const pageSelTag = (await treeCard.locator('.ft-selbar .el-tag').innerText()).trim()
  h.check('第二页全选选中当前页目录', pageSelTag === '已选 2 项', pageSelTag)
  await treeCard.locator('.ft-selbar button', { hasText: '统计占用' }).click()
  let pageTwoSizes = 0
  for (let i = 0; i < 30; i++) {
    pageTwoSizes = await treeCard.locator('.ft-table tbody tr.el-table__row .ft-size').count()
    if (pageTwoSizes >= 2) break
    await p.waitForTimeout(200)
  }
  h.check('第二页统计占用后仍停留在第二页',
    (await treeCard.locator('.ft-pager .el-pager li.is-active').innerText()).trim() === '2', '')
  await treeCard.locator('.ft-pager .el-pager li.number').filter({ hasText: /^\s*1\s*$/ }).click()
  await p.waitForTimeout(400)
  const sortedNames = (await treeCard.locator('.ft-table tbody tr.el-table__row .ft-name').allInnerTexts())
    .map((x) => x.trim())
  h.check('空间统计后默认按占用从大到小排序', sortedNames[0] === 'm12' && sortedNames[1] === 'm11',
    sortedNames.slice(0, 4))

  // 清理测试残留文件
  try { fs.rmSync(uiDir, { recursive: true, force: true }) } catch (e) {}

  h.check('存储插件无 JS 错误', errs.length === 0, errs.slice(0, 3))
  await b.close()
  h.finish('admin/plugin-storage')
})().catch((e) => {
  console.error(e)
  process.exit(1)
})

// 设备详情 Agent 升级：仓库有新版本时显示可更新入口，可打开确认框创建 OTA 任务；
// 能力页可开关「自动更新」（agent 上报 auto_update 后上线/定时自检）。
const fs = require('fs')
const path = require('path')
const h = require('../lib/harness')

const PKG_VER = '9.9.9'

;(async () => {
  const filesDir = process.env.UI_FILES || ''
  if (!filesDir) {
    h.skip('agent 升级用例', '未设置 UI_FILES')
    return h.finish()
  }
  const pkgDir = path.join(filesDir, 'packages/agent', PKG_VER, 'x86_64')
  const pkgPath = path.join(pkgDir, `rtunnel-agent-web-${PKG_VER}-x86_64.tar.gz`)
  let pkgCreated = false
  const cleanup = () => {
    try { fs.rmSync(path.join(filesDir, 'packages'), { recursive: true, force: true }) } catch (e) { /* ignore */ }
  }

  const b = await h.launch()
  const { page: p, errs } = await h.openPage(b)
  await h.login(p)
  const api = (m, pth, data) => p.request[m](h.A + pth, data === undefined ? {} : { data })
  const devBase = '/api/v1/agents/' + encodeURIComponent(h.DEV)
  const waitUntil = async (fn, timeout = 12000) => {
    const end = Date.now() + timeout
    while (Date.now() < end) {
      try { const v = await fn(); if (v) return v } catch (e) { /* retry */ }
      await p.waitForTimeout(300)
    }
    return null
  }

  // 测试设备初始 ota=false（run-ui.sh 的 agent.json）；先开启 OTA 与自动更新开关校验
  const capsOn = await api('put', devBase + '/caps', { ota: true })
  h.check('开启设备 OTA 开关', capsOn.ok() && (await capsOn.json()).ota === true, capsOn.status())

  // ---- 能力页：自动更新开关（此时仓库还没有新包，避免触发真实任务） ----
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV) + '?tab=caps', { waitUntil: 'domcontentloaded' })
  await p.waitForSelector('.caps-kv', { timeout: 20000 })
  await p.waitForSelector('.caps-kv .chips.clickable', { timeout: 8000 })
  await p.waitForTimeout(700)
  const openCaps = async () => {
    await p.locator('.caps-kv .chips.clickable').click()
    await p.waitForSelector('.el-drawer .caps-form', { state: 'visible', timeout: 8000 })
  }
  await openCaps()
  const autoRow = p.locator('.caps-form .vform-row', { hasText: '自动更新' }).first()
  h.check('能力表单有自动更新开关', (await autoRow.count()) > 0)
  await autoRow.locator('.el-switch').click()
  await p.locator('.el-drawer .caps-actions button', { hasText: '保存并下发' }).click()
  const on = await waitUntil(async () => {
    const r = await (await api('get', devBase + '/upgrade')).json()
    return r && r.auto_update === true ? r : null
  })
  h.check('自动更新开启并上报', !!on, on)

  await p.waitForTimeout(600)
  await openCaps()
  await autoRow.locator('.el-switch').click()
  await p.locator('.el-drawer .caps-actions button', { hasText: '保存并下发' }).click()
  const off = await waitUntil(async () => {
    const r = await (await api('get', devBase + '/upgrade')).json()
    return r && r.auto_update === false ? r : null
  })
  h.check('自动更新可关闭', !!off, off)

  // ---- 仓库放入一个更新的安装包：概览显示可更新与升级入口 ----
  fs.mkdirSync(pkgDir, { recursive: true })
  fs.writeFileSync(pkgPath, 'fake-agent-package')
  pkgCreated = true
  await p.goto(h.A + '/#/agents/' + encodeURIComponent(h.DEV), { waitUntil: 'domcontentloaded' })
  await p.reload()
  await p.waitForSelector('.ov-wrap', { timeout: 20000 })
  await p.waitForSelector('.agent-upbar', { timeout: 20000 })
  await p.waitForTimeout(600)
  const bar = (await p.locator('.agent-upbar').innerText()).replace(/\s+/g, ' ')
  h.check('概览显示可更新版本', bar.includes(PKG_VER) && bar.includes('可更新'), bar)
  const sysCard = (await p.locator('.sys-card').innerText()).replace(/\s+/g, ' ')
  h.check('系统信息列出 Agent 可更新', sysCard.includes('可更新 v' + PKG_VER), sysCard.slice(0, 200))
  await h.shot(p, 'agent-upgrade-bar')

  // 打开确认框：写清版本变化、架构/变体与安装包
  await p.locator('.agent-upbar button', { hasText: '升级到' }).click()
  await p.waitForSelector('.el-dialog', { timeout: 8000 })
  await p.waitForTimeout(500)
  const dlgText = (await p.locator('.el-dialog').innerText()).replace(/\s+/g, ' ')
  h.check('确认框写清目标版本', dlgText.includes(PKG_VER), dlgText.slice(0, 200))
  h.check('确认框写清架构与安装包', dlgText.includes('x86_64') && dlgText.includes(`rtunnel-agent-web-${PKG_VER}`), dlgText.slice(0, 260))
  h.check('确认框提示重启与回滚', dlgText.includes('重启') && dlgText.includes('回滚'), dlgText.slice(0, 300))
  await h.shot(p, 'agent-upgrade-dialog')
  await p.locator('.el-dialog__footer button', { hasText: '取消' }).click()
  await p.waitForSelector('.el-dialog', { state: 'hidden', timeout: 5000 }).catch(() => {})

  // 确认升级：真实创建 OTA 任务，接口能查到该设备 9.9.9 的任务，再取消避免真装假包
  await p.locator('.agent-upbar button', { hasText: '升级到' }).click()
  await p.waitForSelector('.el-dialog', { timeout: 8000 })
  await p.locator('.el-dialog__footer button', { hasText: '立即升级' }).click()
  await p.waitForSelector('.el-dialog', { state: 'hidden', timeout: 8000 }).catch(() => {})
  const task = await waitUntil(async () => {
    const r = await (await api('get', '/api/v1/distributions?kind=ota&q=' + encodeURIComponent(h.DEV) + '&per_page=20')).json()
    return ((r && r.items) || []).find((x) => x.devid === h.DEV && x.target_version === PKG_VER) || null
  }, 8000)
  h.check('确认后创建 OTA 任务', !!task, task)
  if (task && ['scheduled', 'queued', 'running'].includes(task.status)) {
    await api('post', '/api/v1/distributions/' + task.id + '/cancel', {})
  }
  h.check('创建任务无 JS 错误', errs.length === 0, errs.slice(0, 3))

  // 清理：恢复能力开关，删掉测试包，避免影响后面用例
  await api('put', devBase + '/caps', { ota: false, auto_update: false }).catch(() => {})
  if (pkgCreated) cleanup()
  await b.close()
  h.finish()
})()

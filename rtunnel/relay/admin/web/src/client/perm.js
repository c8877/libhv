// 接入账号在单台设备上的能力收窄：agent 上报 caps，权限组给 acl。
// 列表和表单都先过这里，避免展示一个点了会被 ACL 拒绝的能力。

// 端口写法："22,8080,9000-9100,*"
export function portAllowed(spec, port) {
  if (!spec) return false
  for (const part of String(spec).split(',')) {
    const one = part.trim()
    if (!one) continue
    if (one === '*') return true
    const dash = one.indexOf('-')
    if (dash < 0) {
      if (Number(one) === Number(port)) return true
    } else {
      const lo = Number(one.slice(0, dash))
      const hi = Number(one.slice(dash + 1))
      if (lo <= port && port <= hi) return true
    }
  }
  return false
}

// 串口写法："/dev/ttyS*,/dev/ttyUSB0"
export function ttyAllowed(spec, path) {
  if (!spec) return false
  for (const part of String(spec).split(',')) {
    const one = part.trim()
    if (!one) continue
    if (one.endsWith('*')) {
      if (path.startsWith(one.slice(0, -1))) return true
    } else if (one === path) {
      return true
    }
  }
  return false
}

export function capsOf(row) {
  const c = (row && row.caps) || {}
  const a = (row && row.acl) || {}
  return {
    ports: (c.ports || []).filter((p) => portAllowed(a.ports, p)),
    tty: (c.tty || []).filter((t) => ttyAllowed(a.tty, t)),
    shell: !!(c.shell && a.shell),
    file: !!(c.file && Number(a.file) > 0),
    svc: !!(c.svc && a.svc),
    ota: !!c.ota,
    exec: !!c.exec,
    local_web: c.local_web,
    nmap: !!c.nmap,
  }
}

export function hasCaps(row) {
  const c = capsOf(row)
  return !!(c.shell || c.ports.length || c.tty.length || c.file || c.svc || c.local_web)
}

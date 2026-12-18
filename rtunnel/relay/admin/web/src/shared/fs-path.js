// 挂载点是宿主绝对路径，文件管理（fs 服务）以设备的 fs_root 为虚拟根：
// 把挂载点换算成文件管理里的虚拟路径，避免把宿主路径直接当虚拟路径去打开
// （fs_root=/opt/data 时虚拟 / 就是 /opt/data，直接打开 /opt/data 会去找 /opt/data/opt/data）。
export function normAbs(p) {
  const parts = String(p || '').trim().split('/').filter(Boolean)
  return parts.length ? '/' + parts.join('/') : '/'
}

// 返回 { ok: true, path } 或 { ok: false, reason }。
// path 是相对 fsRoot 的虚拟路径（fsRoot 自身映射为 /）。
export function mountToFsPath(mount, fsRoot) {
  const m = normAbs(mount)
  const r = normAbs(fsRoot || '/')
  if (r === '/') return { ok: true, path: m }
  if (m === r) return { ok: true, path: '/' }
  if (m.startsWith(r + '/')) return { ok: true, path: m.slice(r.length) }
  return { ok: false, reason: `挂载点 ${m} 不在文件管理根目录（${r}）内，无法切换` }
}

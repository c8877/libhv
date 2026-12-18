// 挂载点 → 文件管理虚拟路径换算单测：fs_root 是沙箱根，宿主挂载点不能直接当虚拟路径用。
import { mountToFsPath } from '../src/shared/fs-path.js'

const cases = [
  ['fs_root=/ 时挂载点即虚拟路径', '/boot', '/', { ok: true, path: '/boot' }],
  ['根挂载点映射到 /', '/', '/', { ok: true, path: '/' }],
  ['挂载点等于 fs_root 映射到 /', '/opt/data', '/opt/data', { ok: true, path: '/' }],
  ['挂载点等于 fs_root 带尾斜杠', '/opt/data/', '/opt/data', { ok: true, path: '/' }],
  ['fs_root 下的子挂载点取相对路径', '/opt/data/files', '/opt/data', { ok: true, path: '/files' }],
  ['fs_root 下的深层挂载点', '/opt/data/a/b', '/opt/data', { ok: true, path: '/a/b' }],
  ['挂载点在 fs_root 之外应拒绝', '/boot', '/opt/data', { ok: false }],
  ['挂载点是 fs_root 的父目录应拒绝', '/opt/data', '/opt/data/files', { ok: false }],
  ['前缀相似但不是父子应拒绝', '/opt/data2', '/opt/data', { ok: false }],
]

let bad = 0
for (const [name, mount, root, want] of cases) {
  const got = mountToFsPath(mount, root)
  const ok = want.ok ? (got.ok === true && got.path === want.path) : (got.ok === false && /不在文件管理根目录/.test(got.reason || ''))
  if (!ok) {
    bad++
    console.error(`[fs-path] FAIL ${name}: got ${JSON.stringify(got)}`)
  }
}
if (bad) process.exit(1)
console.log(`[fs-path] OK: ${cases.length} 条挂载点路径换算用例通过`)

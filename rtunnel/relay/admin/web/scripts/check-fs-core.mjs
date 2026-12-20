// 文件管理器纯逻辑内核单测：路径、排序、展开顺序、选中集合。
import '../../../../shared/web/fs-core.js'

const core = globalThis.RtunnelFsCore
const cases = []

function check(name, cond, detail) {
  cases.push({ name, ok: !!cond, detail })
}

check('join 根目录', core.join('/', 'a') === '/a', core.join('/', 'a'))
check('join 子目录', core.join('/a', 'b') === '/a/b', core.join('/a', 'b'))
check('parentOf 根', core.parentOf('/') === '/', core.parentOf('/'))
check('parentOf 一层', core.parentOf('/a') === '/', core.parentOf('/a'))
check('parentOf 深层', core.parentOf('/a/b/c') === '/a/b', core.parentOf('/a/b/c'))
check('baseName 文件', core.baseName('/a/b/c.txt') === 'c.txt', core.baseName('/a/b/c.txt'))
check('baseName 无斜杠', core.baseName('c.txt') === 'c.txt', core.baseName('c.txt'))

check('展开路径父目录先于子目录',
  JSON.stringify(core.sortExpandedPaths(['/a/b/c', '/a', '/a/b', '/z'])) ===
  JSON.stringify(['/a', '/z', '/a/b', '/a/b/c']),
  core.sortExpandedPaths(['/a/b/c', '/a', '/a/b', '/z']))

const entries = [
  { name: 'b.txt', type: 'file', size: 20, mtime: 3 },
  { name: 'a_dir', type: 'dir', size: 0, mtime: 1 },
  { name: 'a.txt', type: 'file', size: 10, mtime: 2 },
  { name: 'z_dir', type: 'dir', size: 0, mtime: 4 },
]
const names = (list) => list.map((x) => x.name)

check('按名称升序且目录在前',
  JSON.stringify(names(core.sortEntries(entries.slice(), { key: 'name', dir: 1 }, '/')).slice(0, 2)) ===
  JSON.stringify(['a_dir', 'z_dir']),
  names(core.sortEntries(entries.slice(), { key: 'name', dir: 1 }, '/')))
check('按名称降序仍目录在前',
  JSON.stringify(names(core.sortEntries(entries.slice(), { key: 'name', dir: -1 }, '/')).slice(0, 2)) ===
  JSON.stringify(['z_dir', 'a_dir']),
  names(core.sortEntries(entries.slice(), { key: 'name', dir: -1 }, '/')))
check('按大小升序文件数值正确',
  JSON.stringify(names(core.sortEntries(entries.slice(), { key: 'size', dir: 1 }, '/',
    (e) => (e.type === 'dir' ? null : e.size)))) ===
  JSON.stringify(['a.txt', 'b.txt', 'a_dir', 'z_dir']),
  names(core.sortEntries(entries.slice(), { key: 'size', dir: 1 }, '/',
    (e) => (e.type === 'dir' ? null : e.size))))
const sized = core.sortEntries(entries.slice(), { key: 'size', dir: 1 }, '/', (e, p) => {
  if (e.type === 'dir') return p.endsWith('a_dir') ? 5 : null
  return e.size
})
check('未统计目录排最后', names(sized)[names(sized).length - 1] === 'z_dir', names(sized))
check('已统计目录按大小插入', names(sized)[0] === 'a_dir' || names(sized).indexOf('a_dir') < names(sized).indexOf('z_dir'),
  names(sized))

const sel = new Set(['/a', '/a/b', '/a/b/c', '/a/x', '/y/z'])
check('selectedRoots 折叠已选祖先的后代',
  JSON.stringify(core.selectedRoots(sel, '/').slice().sort()) === JSON.stringify(['/a', '/y/z']),
  core.selectedRoots(sel, '/'))
check('partialDirs 标出未选中但含后代的祖先',
  !core.partialDirs(new Set(['/a', '/a/b/c']), '/').has('/a') &&
  core.partialDirs(new Set(['/a/b/c']), '/').has('/a') &&
  core.partialDirs(new Set(['/a/b/c']), '/').has('/a/b'),
  Array.from(core.partialDirs(new Set(['/a/b/c']), '/')))

const items = ['/a', '/b', '/c', '/d']
const r = core.rangeBounds(items, '/d', '/b')
check('rangeBounds 规范化起止', r && r.a === 1 && r.b === 3, r)
check('rangeBounds 缺项返回 null', core.rangeBounds(items, '/x', '/b') === null,
  core.rangeBounds(items, '/x', '/b'))

let bad = 0
for (const c of cases) {
  if (c.ok) { console.log('  ok  ' + c.name) }
  else { bad++; console.error('  FAIL ' + c.name + ' - ' + JSON.stringify(c.detail)) }
}
if (bad) {
  console.error(`[fs-core] ${bad}/${cases.length} 失败`)
  process.exit(1)
}
console.log(`[fs-core] OK: ${cases.length} 条用例通过`)

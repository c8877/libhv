// 插件开放平台 v2 测试辅助：commit 必填元数据与合法 README。
// commit 校验 v2：schema/publisher/type/category/tags/keywords/license 齐全，
// README 一级标题 + 至少两个 ## 分节（有 ops 时其中一节需含「操作/op」）。
function meta(o) {
  const m = Object.assign({
    schema: 2, kind: 'agent', id: 'sysop-host', name: '主机与系统（测试）',
    version: '9.9.9', arch: 'x86_64', description: '插件中心 UI 测试',
    changelog: 'ui test', publisher: 'official',
    type: 'ops', category: 'system', tags: ['测试'], keywords: ['ui-test'], license: 'MIT',
    default_enabled: true,
  }, o || {})
  return m
}

function readme(title, body) {
  return '# ' + (title || '插件') + '\n\n## 功能\n' + (body || '插件中心 UI 测试') +
    '\n\n## 操作\n- 测试\n'
}

function commitBody(o) {
  const m = meta(o)
  return {
    kind: m.kind, id: m.id, version: m.version, arch: m.arch, dir: m.dir, name: 'lib' + m.id + '.so',
    label: m.name, description: m.description, changelog: m.changelog,
    doc: m.doc || readme(m.name, m.description), meta: m,
  }
}

module.exports = { meta, readme, commitBody }

// 插件界面 schema 的版本门。
//
// 插件在自己 ui_json 的顶层写 `"schema_version": N`，缺省按 1（版本号引入之前
// 发布的插件）。agent 加载时会拒掉高于自身支持的版本，但管理台前端可能比 agent
// 旧（relay 不跟着每台设备升级），所以这里再判一次：超版本不阻止渲染，只提示
// "界面比本管理台新"，未识别的卡片由 PluginCards 渲染成占位行。
export const UI_SCHEMA_VERSION = 6

// 返回提示文案；版本兼容或没有界面时返回空串。
export function schemaNote(v) {
  const n = Number(v || 0)
  if (!n || n <= UI_SCHEMA_VERSION) return ''
  return `该插件的界面版本 ${n} 高于本管理台支持的 ${UI_SCHEMA_VERSION}，未识别的卡片会显示为占位；升级 relay 后完整显示`
}

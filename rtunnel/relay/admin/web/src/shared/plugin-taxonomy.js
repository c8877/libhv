// 插件平台字典（类型/功能分类/标签别名）共享缓存：发现页过滤、列表类型展示共用。
import { reactive } from 'vue'
import { Api } from './api.js'

export const taxonomy = reactive({
  loaded: false,
  loading: false,
  types: [],
  categories: [],
  aliases: [],
  tags: [],
})

let pending = null

export function loadTaxonomy(force = false) {
  if (taxonomy.loaded && !force) return Promise.resolve(taxonomy)
  if (pending) return pending
  taxonomy.loading = true
  pending = Api.get('/api/v1/plugin-taxonomy')
    .then((r) => {
      taxonomy.types = (r && r.types) || []
      taxonomy.categories = (r && r.categories) || []
      taxonomy.aliases = (r && r.aliases) || []
      taxonomy.tags = (r && r.tags) || []
      taxonomy.loaded = true
      return taxonomy
    })
    .catch(() => taxonomy)
    .finally(() => {
      taxonomy.loading = false
      pending = null
    })
  return pending
}

export function typeName(key) {
  const t = taxonomy.types.find((x) => x.key === key)
  return t ? (t.name || t.key) : (key || '—')
}

export function categoryName(key) {
  const c = taxonomy.categories.find((x) => x.key === key)
  return c ? (c.name || c.key) : (key || '—')
}

export function enabledTypes() {
  return taxonomy.types.filter((t) => t.enabled !== false)
}

export function enabledCategories(typeKey = '') {
  return taxonomy.categories.filter((c) => c.enabled !== false && (!typeKey || c.type_key === typeKey))
}

export function categoryTypeOf(key) {
  const c = taxonomy.categories.find((x) => x.key === key)
  return c ? c.type_key : ''
}

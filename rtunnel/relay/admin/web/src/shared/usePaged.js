// 列表分页切片：数据量小在本地切页，避免每个页面重复写 computed + 重置逻辑。
// 用法：const { page, per, total, rows } = usePaged(filtered, { per: 20, reset: [q] })
import { computed, ref, watch } from 'vue'

export function usePaged(source, opts = {}) {
  const per = typeof opts === 'number' ? opts : (Number(opts.per) || 20)
  const page = ref(1)
  const total = computed(() => (source.value || []).length)
  const rows = computed(() => (source.value || []).slice((page.value - 1) * per, page.value * per))
  if (opts.reset) watch(opts.reset, () => { page.value = 1 })
  watch(total, (n) => {
    const max = Math.max(1, Math.ceil(n / per))
    if (page.value > max) page.value = max
  })
  return { page, per, total, rows }
}

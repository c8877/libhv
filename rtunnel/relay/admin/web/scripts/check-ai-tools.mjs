// AI 工具清单的契约检查。
//
// 工具声明在 backend/ai/ai_tools.cpp 的 toolDefs()，执行分派在同一文件的
// aiRunToolIn()（`if (name == "...")`）。两处是手写的，漏一处就是「模型看得见
// 工具、调了却没实现」或者「实现了但没声明」。这里做集合比对，不解析语义。
//
// 另检查每个工具的第一行说明非空——描述是模型选工具的唯一依据，空描述等于没声明。
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const here = path.dirname(fileURLToPath(import.meta.url))
const src = path.resolve(here, '../../backend/ai/ai_tools.cpp')
const text = fs.readFileSync(src, 'utf8')

// 声明：fn("name", "描述", ...)，允许 fn( 后换行（写类工具的排版）
const declared = [...text.matchAll(/\bfn\(\s*"([a-z_]+)"\s*,\s*("(?:[^"\\]|\\.)*")/g)]
// 分派：name == "x"（含 || 串联与 else if）
// 只认工具分派里的 name（避免 pending[j].name / item.name 这类字段比较被误判）
const handled = new Set([...text.matchAll(/(?<![.\w])name\s*==\s*"([a-z_]+)"/g)].map((m) => m[1]))

const bad = []
const seen = new Set()
for (const m of declared) {
  const [, name, desc] = m
  if (seen.has(name)) bad.push(`工具重复声明: ${name}`)
  seen.add(name)
  if (desc.length <= 2) bad.push(`工具没有说明: ${name}`)
}

for (const name of seen) {
  if (!handled.has(name)) bad.push(`工具已声明但没有分派: ${name}`)
}
for (const name of handled) {
  if (!seen.has(name)) bad.push(`有分派但没有声明: ${name}`)
}

if (bad.length) {
  for (const b of bad) console.error('[ai-tools] FAIL ' + b)
  process.exit(1)
}

// 期望值随工具增减调整：数字写死是为了让「新增工具却忘了看这里」变成一次显式确认。
const EXPECT = 21
if (seen.size !== EXPECT) {
  console.error(`[ai-tools] FAIL 工具数 ${seen.size}，预期 ${EXPECT}（改工具清单时同步这个数字）`)
  process.exit(1)
}

console.log(`[ai-tools] OK: ${seen.size} 个工具都有声明、说明与分派`)

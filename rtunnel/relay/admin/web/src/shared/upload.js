// 大文件分片上传：小文件一次 POST；大文件 8 MiB 分片 append + finalize。
// 安装包（deploy）与插件包（plugins）同一套写法；url 可以已经带查询串（sep 传 &）。
export async function postChunk(url, blob) {
  const r = await fetch(url, {
    method: 'POST',
    body: blob,
    headers: { 'X-Requested-With': 'fetch' },
  })
  if (!r.ok) {
    let msg = 'HTTP ' + r.status
    try {
      const j = await r.json()
      if (j && j.error) msg = j.error
    } catch (e) { /* 非 JSON */ }
    throw new Error(msg)
  }
}

export async function uploadFileChunked({ url, sep = '?', file, onProgress }) {
  const q = (s) => url + sep + s
  const CHUNK = 8 * 1024 * 1024
  const report = (n) => { if (onProgress) onProgress(n) }
  if (file.size <= CHUNK) {
    await postChunk(url, file)
    report(100)
    return
  }
  const uid = Math.random().toString(36).slice(2) + Date.now().toString(36)
  let off = 0
  while (off < file.size) {
    const chunk = file.slice(off, off + CHUNK)
    await postChunk(q(`append=1&upload=${uid}&offset=${off}`), chunk)
    off += chunk.size
    report(Math.min(100, Math.round((off / file.size) * 100)))
  }
  await postChunk(q(`finalize=1&upload=${uid}`), new Blob([]))
  report(100)
}

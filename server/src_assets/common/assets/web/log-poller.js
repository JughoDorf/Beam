// A single request at a time, with validators kept only in memory. Changing the
// scope, hiding the page or unmounting invalidates any outstanding response.
export function createLogPoller({ onUpdate, onError, onBusy = () => {}, fetchImpl = fetch }) {
  let pending, scope, etag = '', disposed = false
  function cancel() {
    const old = pending
    pending = undefined
    old?.abort()
    onBusy(false)
  }
  async function refresh(tail = true) {
    if (disposed) return
    if (scope !== tail) { cancel(); etag = ''; scope = tail }
    if (pending) return
    const request = new AbortController()
    pending = request
    onBusy(true)
    try {
      const response = await fetchImpl('./api/logs' + (tail ? '?tail=1' : ''), {
        credentials: 'include', cache: 'no-store', signal: request.signal,
        headers: etag ? { 'If-None-Match': etag } : {}
      })
      if (response.status === 304) return
      if (!response.ok) throw new Error('Не удалось загрузить журнал (' + response.status + ')')
      const charset = /charset=([^;]+)/i.exec(response.headers.get('Content-Type') || '')?.[1]?.trim() || 'utf-8'
      const text = new TextDecoder(charset).decode(await response.arrayBuffer())
      if (pending !== request || disposed) return
      etag = response.headers.get('ETag') || ''
      onUpdate(text, response.headers.get('X-Beam-Log-Truncated') === '1')
    } catch (error) {
      if (pending === request && !disposed && error.name !== 'AbortError') onError(error)
    } finally {
      if (pending === request) { pending = undefined; onBusy(false) }
    }
  }
  return { refresh, cancel, stop() { disposed = true; cancel() } }
}

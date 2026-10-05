// Beam/Moonlight expect brackets around IPv6 when an HTTP port is supplied.
export function connectionAddress(input, port) {
  if (!Number.isInteger(port) || port < 1 || port > 65535) return ''
  let host = input.trim()
  if (!host || host.length > 253 || /[\s/\\?#@%]/.test(host)) return ''
  if (host.startsWith('[') && host.endsWith(']')) host = host.slice(1, -1)
  if (host.includes(':')) {
    try { return `${new URL(`http://[${host}]/`).hostname}:${port}` } catch { return '' }
  }
  if (/^[0-9.]+$/.test(host)) {
    const parts = host.split('.')
    if (parts.length !== 4 || parts.some(p => !/^\d{1,3}$/.test(p) || Number(p) > 255 || String(Number(p)) !== p)) return ''
  } else {
    const labels = host.split('.')
    if (labels.some(p => p.length > 63 || !/^[a-zA-Z0-9](?:[a-zA-Z0-9-]*[a-zA-Z0-9])?$/.test(p))) return ''
  }
  return `${host}:${port}`
}

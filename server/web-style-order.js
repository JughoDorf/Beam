// Vite injects bundled Bootstrap CSS after the public theme links from EJS.
// Apply Beam's shared styles after that bundle, then keep page-specific rules last.
export function orderBeamStyles(html) {
  if (!/<\/head>/i.test(html)) return html
  const links = [], inline = []
  return html.replace(/<head\b[^>]*>[\s\S]*?<\/head>/i, head => {
    head = head.replace(/<link\b[^>]*\bhref=["'](?:\.\/|\/)?assets\/css\/(?:sunshine-base|beam)\.css["'][^>]*>/gi,
      tag => { links.push(tag); return '' })
    if (!links.length) return head
    head = head.replace(/<style\b[^>]*>[\s\S]*?<\/style>/gi,
      tag => { inline.push(tag); return '' })
    return head.replace(/\s*<\/head>/i, '\n' + [...links, ...inline, '</head>'].join('\n'))
  })
}

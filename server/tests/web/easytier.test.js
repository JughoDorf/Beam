import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
const source = readFileSync(new URL('../../src_assets/common/assets/web/EasyTier.vue', import.meta.url), 'utf8')
const component = vm.runInNewContext(source.match(/<script>([\s\S]*?)<\/script>/)[1].replace('export default', '(') + ')')
function fixture() {
  const ctx = component.data()
  for (const [name, method] of Object.entries(component.methods)) ctx[name] = method.bind(ctx)
  for (const [name, getter] of Object.entries(component.computed)) Object.defineProperty(ctx, name, { get: getter.bind(ctx) })
  return ctx
}
test('Automatic selection waits for final protocol results and leaves saved identity to the backend', () => {
  const ctx = fixture(); ctx.settings.peers = 'tcp://old.example:11010'; ctx.pendingAuto = true
  ctx.state = { node_check: { checking: true, recommended: 'tcp://first.example:11010' } }
  ctx.applyCheckedNodes(); assert.equal(ctx.settings.peers, 'tcp://old.example:11010')
  ctx.state.node_check = { checking: false, recommended: 'tcp://first.example:11010 udp://backup.example:11010' }
  ctx.applyCheckedNodes()
  assert.equal(ctx.settings.peers, 'tcp://first.example:11010\nudp://backup.example:11010')
  assert.equal(ctx.pendingAuto, false)
})
test('Failed selection and diagnostic-only checks preserve manual node choices', () => {
  const ctx = fixture(); ctx.settings.peers = 'udp://home.example:11010'
  ctx.pendingAuto = true; ctx.state = { node_check: { checking: false, recommended: '' } }; ctx.applyCheckedNodes()
  assert.equal(ctx.settings.peers, 'udp://home.example:11010')
  ctx.state.node_check.recommended = 'tcp://other.example:11010'; ctx.applyCheckedNodes()
  assert.equal(ctx.settings.peers, 'udp://home.example:11010')
})
test('Unsaved common pools disable invitation generation and start', () => {
  const ctx = fixture(); ctx.state = { settings: { peers: 'tcp://first.example:11010 udp://backup.example:11010', listen: 11010, direct_only: false } }
  ctx.settings = { ...ctx.state.settings, peers: 'tcp://first.example:11010\nudp://backup.example:11010' }
  assert.equal(ctx.settingsChanged, false)
  ctx.settings.peers = 'tcp://changed.example:11010'; assert.equal(ctx.settingsChanged, true)
  assert.equal(ctx.state.settings.peers, 'tcp://first.example:11010 udp://backup.example:11010')
})
test('Automatic and diagnostic checks send distinct requests without modifying a saved profile', async () => {
  const ctx = fixture(); ctx.settings.peers = 'udp://home.example:11010'
  let request
  ctx.request = async body => { request = body; return { easytier: { node_check: { checking: true } } } }
  await ctx.checkNodes(true); assert.equal(request.operation, 'nodes'); assert.equal(request.peers, '')
  await ctx.checkNodes(false); assert.equal(request.peers, 'udp://home.example:11010')
})

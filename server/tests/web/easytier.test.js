import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
const source = readFileSync(new URL('../../src_assets/common/assets/web/EasyTier.vue', import.meta.url), 'utf8')
const saved = { peers: 'udp://fast.example:11010 tcp://backup.example:11010', listen: 11010, direct_only: false }
const configured = () => ({ supported: true, installed: true, configured: true, running: false, address: '10.213.91.1:49000', settings: { ...saved } })
function fixture(globals = {}) {
  const component = vm.runInNewContext(source.match(/<script>([\s\S]*?)<\/script>/)[1].replace('export default', '(') + ')', {
    btoa: text => Buffer.from(text, 'binary').toString('base64'), setTimeout: () => 1, clearTimeout() {}, ...globals
  })
  const ctx = component.data()
  for (const [name, method] of Object.entries(component.methods)) ctx[name] = method.bind(ctx)
  for (const [name, getter] of Object.entries(component.computed)) Object.defineProperty(ctx, name, { get: getter.bind(ctx) })
  return ctx
}
const plain = value => JSON.parse(JSON.stringify(value))

test('Automatic routing and external addresses distinguish observation from reachability', () => {
  assert.match(source, /Beam автоматически устанавливает прямую связь/)
  assert.match(source, /state\.external_ips\.join/)
  assert.match(source, /не подтверждают доступность входящих соединений/)
})

test('Create sends one server-owned operation; partial checks never generate a link', async () => {
  const ctx = fixture(); const calls = []
  ctx.request = async body => { calls.push(body); return { easytier: { ...configured(), setup: { busy: true, phase: 'checking' }, node_check: { checking: true, recommended: 'udp://partial.example:11010' } } } }
  await ctx.createNetwork()
  assert.deepEqual(plain(calls.filter(Boolean)), [{ operation: 'setup' }])
  assert.equal(ctx.working, true); assert.equal(ctx.canStop, true); assert.equal(ctx.primaryLabel, 'Настраиваем сеть…'); assert.equal(ctx.invitation, '')
})
test('Re-enable preserves identity and endpoints without checking or configuring again', async () => {
  const ctx = fixture(); ctx.state = configured(); ctx.settings = { ...saved }; const calls = []
  ctx.request = async body => { calls.push(body); return body?.operation === 'invite' ? { invitation: { version: 1, peers: saved.peers } } : { easytier: { ...configured(), running: true, ready: true } } }
  await ctx.createNetwork()
  assert.deepEqual(plain(calls.filter(Boolean).map(body => body.operation)), ['start', 'invite'])
  assert.equal(ctx.primaryLabel, 'Сеть включена'); assert.match(ctx.invitation, /^beam-easytier:v1:/)
})
test('Final state loads the saved invitation automatically', async () => {
  const ctx = fixture(); const calls = []
  ctx.request = async body => { calls.push(body); return body ? { invitation: { version: 1, peers: saved.peers, subnet: '10.213.91.0' } } : { easytier: { ...configured(), running: true, ready: true, setup: { busy: false, phase: 'ready' } } } }
  await ctx.load(true)
  assert.deepEqual(plain(calls.filter(Boolean)), [{ operation: 'invite', peers: '' }])
  const decoded = JSON.parse(Buffer.from(ctx.invitation.split(':').at(-1), 'base64url').toString())
  assert.equal(decoded.peers, saved.peers); assert.equal(ctx.state.invitation, undefined)
})
test('Hidden invitations survive polling and changed saved pools invalidate old links', async () => {
  const ctx = fixture(); let state = configured(); let invitations = 0
  ctx.request = async body => body ? (invitations++, { invitation: { version: 1, peers: state.settings.peers } }) : { easytier: state }
  await ctx.load(true); ctx.hideInvitation(); await ctx.load(false)
  assert.equal(invitations, 1); assert.equal(ctx.invitation, '')
  await ctx.invite(); state = { ...configured(), settings: { ...saved, peers: 'udp://changed.example:11010' } }; await ctx.load(false)
  assert.equal(invitations, 3); assert.equal(ctx.settings.peers, state.settings.peers)
})
test('Polling preserves unsaved manual settings without generating a mismatched link', async () => {
  const ctx = fixture(); ctx.state = configured(); ctx.settings = { ...saved, peers: 'udp://manual.example:11010' }
  ctx.request = async body => { assert.equal(body, undefined); return { easytier: configured() } }
  await ctx.load(false)
  assert.equal(ctx.settings.peers, 'udp://manual.example:11010'); assert.equal(ctx.settingsChanged, true); assert.equal(ctx.invitation, '')
})
test('Failed setup remains visible and is not hidden by automatic invitation generation', async () => {
  const ctx = fixture(); ctx.state = configured(); ctx.settings = { ...saved }
  ctx.request = async body => { if (body) throw new Error('Нет доступных узлов'); return { easytier: configured() } }
  await ctx.act('setup'); assert.equal(ctx.error, 'Нет доступных узлов'); assert.equal(ctx.invitation, '')
  ctx.error = ''; ctx.request = async body => { assert.equal(body, undefined); return { easytier: { ...configured(), setup: { phase: 'failed', error: 'Ошибка адаптера', busy: false } } } }
  await ctx.load(false); assert.equal(ctx.phaseText, 'Требуется повторная попытка'); assert.equal(ctx.invitation, '')
})
test('Cancel issues stop while the server job is checking nodes', async () => {
  const ctx = fixture(); ctx.state = { setup: { busy: true, phase: 'checking' } }; const calls = []
  ctx.request = async body => { calls.push(body); return { easytier: { setup: { busy: false, phase: 'cancelled' }, running: false } } }
  await ctx.act('stop'); assert.deepEqual(plain(calls.filter(Boolean)), [{ operation: 'stop' }]); assert.equal(ctx.working, false); assert.equal(ctx.canStop, false)
})
test('Polling recovers after a temporary network error without erasing an operation error', async () => {
  const ctx = fixture(); ctx.error = 'Ошибка операции'; let fail = true;
  ctx.request = async () => { if (fail) throw new Error('Сервер недоступен'); return { easytier: configured() } }
  await ctx.load(false); assert.equal(ctx.loadError, 'Сервер недоступен'); fail = false; await ctx.load(false)
  assert.equal(ctx.loadError, ''); assert.equal(ctx.error, 'Ошибка операции'); assert.equal(ctx.invitation, '')
})
test('Diagnostic checks leave manual endpoints unchanged', async () => {
  const ctx = fixture(); ctx.settings.peers = 'udp://home.example:11010'; let request
  ctx.request = async body => { request = body; return { easytier: { node_check: { checking: true } } } }
  await ctx.checkNodes(); assert.deepEqual(plain(request), { operation: 'nodes', peers: 'udp://home.example:11010' }); assert.equal(ctx.settings.peers, 'udp://home.example:11010')
})
test('External TOML export downloads the API configuration under a fixed filename', async () => {
  const downloads = []; let contents, revoked
  const link = { click() { downloads.push([this.href, this.download]) }, remove() {} }
  const ctx = fixture({ Blob: class { constructor(parts) { contents = parts.join('') } }, URL: { createObjectURL: () => 'blob:private', revokeObjectURL: url => { revoked = url } }, document: { createElement: () => link, body: { appendChild() {} } }, setTimeout: callback => { callback(); return 1 } })
  ctx.joinAddress = 'udp://home.example:11010'
  ctx.request = async body => { assert.deepEqual(plain(body), { operation: 'export', peers: ctx.joinAddress }); return { configuration: 'dhcp = true\n', filename: '../../unsafe' } }
  await ctx.exportClient()
  assert.deepEqual(downloads, [['blob:private', 'Beam-EasyTier-client.toml']]); assert.equal(contents, 'dhcp = true\n'); assert.equal(revoked, 'blob:private'); assert.equal(ctx.busy, false)
})
test('Export failure creates no file; private API requests include credentials and disable caching', async () => {
  const ctx = fixture({ document: { createElement() { assert.fail('No download on API failure') } } })
  ctx.request = async () => { throw new Error('Нет сохранённой сети') }; await ctx.exportClient()
  assert.equal(ctx.error, 'Нет сохранённой сети'); assert.equal(ctx.busy, false)
  let options
  const api = fixture({ fetch: async (url, init) => { assert.equal(url, './api/beam/easytier'); options = init; return { ok: true, json: async () => ({ status: true }) } } })
  await api.request({ operation: 'setup' })
  assert.equal(options.credentials, 'include'); assert.equal(options.cache, 'no-store'); assert.equal(options.method, 'POST'); assert.equal(JSON.parse(options.body).operation, 'setup')
})
test('A new ID asks first, then replaces the key and selects nodes again', async () => {
  const ctx = fixture(); ctx.state = { ...configured(), id: '482 913 557' }; ctx.settings = { ...saved }; const calls = []
  ctx.request = async body => { calls.push(body); return { easytier: { ...configured(), id: '731 004 218' } } }
  await ctx.changeId()
  assert.equal(ctx.confirmId, true); assert.deepEqual(calls, [])
  await ctx.changeId()
  // No invitation for the old key in between; a new one may follow the started setup.
  assert.deepEqual(plain(calls.filter(Boolean).map(body => body.operation)).slice(0, 2), ['id', 'setup'])
  assert.equal(ctx.confirmId, false); assert.equal(ctx.state.id, '731 004 218')
})
test('A refused ID change does not start node selection', async () => {
  const ctx = fixture(); ctx.state = configured(); ctx.confirmId = true; const calls = []
  ctx.request = async body => { calls.push(body); if (body) throw new Error('Отключите EasyTier'); return { easytier: configured() } }
  await ctx.changeId()
  assert.deepEqual(plain(calls.filter(Boolean)), [{ operation: 'id' }]); assert.equal(ctx.error, 'Отключите EasyTier')
})
test('The invitation is regenerated when the ID changes', async () => {
  const ctx = fixture(); let state = { ...configured(), id: '482 913 557' }; let invitations = 0
  ctx.request = async body => body ? (invitations++, { invitation: { version: 1, peers: saved.peers } }) : { easytier: state }
  await ctx.load(true); assert.equal(invitations, 1)
  state = { ...state, id: '731 004 218' }; await ctx.load(false)
  assert.equal(invitations, 2)
})

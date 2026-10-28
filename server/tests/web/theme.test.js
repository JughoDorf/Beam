// Regression: applying a stored theme must not throw before the Vue app mounts.
import assert from 'node:assert/strict'
import { test } from 'node:test'

for (const [saved, darkSystem, expectedTheme, expectedBootstrap] of [
  ['dark', false, 'dark', 'dark'],
  ['light', true, 'light', 'light'],
  ['dracula', false, 'dracula', 'dark'],
  ['ocean', true, 'ocean', 'light'],
  ['swiss-light', true, 'swiss-light', 'light'],
  ['swiss-dark', false, 'swiss-dark', 'dark'],
  ['auto', true, 'swiss-dark', 'dark'],
  ['auto', false, 'swiss-light', 'light'],
  [null, true, 'swiss-dark', 'dark'],
  [null, false, 'swiss-light', 'light'],
]) {
  test(`theme startup: ${saved ?? 'unset'} / system dark=${darkSystem}`, async () => {
    let systemDark = darkSystem
    const listeners = []
    const writes = []
    const dataset = {}
    globalThis.localStorage = { getItem: () => saved, setItem: (...args) => writes.push(args) }
    globalThis.document = { documentElement: { dataset }, querySelector: () => null }
    globalThis.window = {
      matchMedia: () => ({ matches: systemDark, addEventListener: (_, listener) => listeners.push(listener) }),
      addEventListener: () => {},
    }
    const theme = await import(`../../src_assets/common/assets/web/theme.js?case=${saved}-${darkSystem}`)
    assert.equal(theme.getPreferredTheme(), saved || 'auto', 'an unset preference selects automatic mode')
    theme.loadAutoTheme()
    theme.loadAutoTheme()
    assert.equal(dataset.theme, expectedTheme)
    assert.equal(dataset.bsTheme, expectedBootstrap)
    assert.equal(listeners.length, 1, 'mounting another component must not duplicate system-theme listeners')
    systemDark = !systemDark
    listeners[0]()
    if (saved === 'auto' || saved === null) {
      assert.equal(dataset.theme, systemDark ? 'swiss-dark' : 'swiss-light')
      assert.equal(dataset.bsTheme, systemDark ? 'dark' : 'light')
      systemDark = !systemDark
      listeners[0]()
      assert.equal(dataset.theme, expectedTheme, 'automatic mode follows a second system change')
    } else {
      assert.equal(dataset.theme, expectedTheme, 'system changes must preserve the selected custom theme')
      assert.equal(dataset.bsTheme, expectedBootstrap)
    }
    assert.deepEqual(writes, [], 'startup and system changes must not persist a resolved palette over automatic mode')
  })
}

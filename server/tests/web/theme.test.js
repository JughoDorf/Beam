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
  ['auto', true, 'dark', 'dark'],
  [null, false, 'light', 'light'],
]) {
  test(`theme startup: ${saved ?? 'unset'} / system dark=${darkSystem}`, async () => {
    let systemDark = darkSystem
    const listeners = []
    const dataset = {}
    globalThis.localStorage = { getItem: () => saved }
    globalThis.document = { documentElement: { dataset }, querySelector: () => null }
    globalThis.window = {
      matchMedia: () => ({ matches: systemDark, addEventListener: (_, listener) => listeners.push(listener) }),
      addEventListener: () => {},
    }
    const theme = await import(`../../src_assets/common/assets/web/theme.js?case=${saved}-${darkSystem}`)
    theme.loadAutoTheme()
    theme.loadAutoTheme()
    assert.equal(dataset.theme, expectedTheme)
    assert.equal(dataset.bsTheme, expectedBootstrap)
    assert.equal(listeners.length, 1, 'mounting another component must not duplicate system-theme listeners')
    systemDark = !systemDark
    listeners[0]()
    if (saved === 'auto' || saved === null) {
      assert.equal(dataset.theme, systemDark ? 'dark' : 'light')
    } else {
      assert.equal(dataset.theme, expectedTheme, 'system changes must preserve the selected custom theme')
    }
  })
}

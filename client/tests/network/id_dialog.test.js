const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const source = fs.readFileSync(path.join(__dirname, '../../app/gui/PcView.qml'), 'utf8');
const begin = source.match(/function begin\(id, userName, pass\)\s*\{([\s\S]*?)\n        \}/)[1];

// Execute the production QML handler with synchronous state notifications, as in Qt.
for (const prior of ['ready', 'old-error']) {
  test(`Starting an ID connection cannot complete from ${prior} before connectId runs`, () => {
    let started = false, premature = false, timer = false;
    const state = { busy: false, ready: prior === 'ready', error: prior === 'old-error' };
    const context = vm.createContext({ id: '482 913 557', userName: 'test', pass: 'test-only',
      open() {}, idTimeout: { stop() { timer = false; }, restart() { timer = true; } },
      check() { if (!state.busy && (state.ready || state.error)) { premature = !started; context.waiting = false; } },
      BeamEasyTier: { canonicalId: id => id, connectId() { started = true; state.busy = true; state.error = false; },
        set active(value) { if (value) context.check(); } } });
    vm.runInContext(begin, context);
    assert.equal(premature, false);
    assert.equal(started, true);
    assert.equal(context.waiting, true);
    assert.equal(timer, true);
  });
}
test('An immediate missing-module error does not restart the ID timeout', () => {
  let timer = false;
  const context = vm.createContext({ id: '482 913 557', userName: 'test', pass: 'test-only', open() {},
    check() {}, idTimeout: { stop() { timer = false; }, restart() { timer = true; } },
    BeamEasyTier: { canonicalId: id => id, connectId() { context.waiting = false; }, set active(value) {} } });
  vm.runInContext(begin, context);
  assert.equal(timer, false);
});

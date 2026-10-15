# Server web checks

Run unit tests with `node --test tests/web/*.test.js` (expand the glob in PowerShell).
Build the web assets with `npm run build` before running browser checks.

With Playwright available through node_modules or NODE_PATH:

```text
node tests/web/theme_buttons.cjs screenshots/themes
node tests/web/layout.cjs build/assets/web screenshots/layouts
```

BEAM_TEST_CHROME can select an installed Chromium executable for headless tests.
The layout check hosts only built static files and a synthetic GET-only API on an
ephemeral loopback port. It does not start Beam, change real settings or create
network adapters. It verifies seven pages at three widths in light and dark themes,
theme-menu keyboard access, actual bundled CSS color precedence, horizontal bounds
and the distinction between browsing and editing configuration. Fixture writes
and browser exceptions fail the check. Screenshots use synthetic accounts/displays.
The diagnostics page checks bounded/full-log selection, full-file search and a
conditional refresh. `log_poller.test.js` covers overlap, cancellation, stale bodies,
unmounting, charset decoding, 304 responses and error recovery without a live server.

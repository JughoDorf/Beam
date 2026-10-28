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
network adapters. It verifies seven pages at three widths in standard and
Neo-Swiss light/dark themes, a short 360 × 520 theme menu, arrow-key navigation
through every choice, Escape focus return, actual bundled CSS color precedence, horizontal bounds
and the distinction between browsing and editing configuration. Fixture writes
and browser exceptions fail the check. Screenshots use synthetic accounts/displays.
The diagnostics page checks bounded/full-log selection, full-file search and a
conditional refresh. `log_poller.test.js` covers overlap, cancellation, stale bodies,
unmounting, charset decoding, 304 responses and error recovery without a live server.

`theme_buttons.cjs` checks primary buttons across all palettes and Swiss filled/outline semantic
buttons in idle, hover, active, disabled and focus states, plus badges, status text,
placeholders and the selected theme item. Computed Swiss text
colors must reach 4.5:1 contrast on every surface; dark checked controls use dark
marks on their pale fill. The layout test also requires the bundled Onest font to
load and both Swiss choices to persist across reloads.

Four compact system-theme cases also verify fresh/unset and stored automatic
mode in both system appearances. They exercise live OS changes, fixed manual
themes, switching back to automatic, selected-state labels and reload persistence.
These cases write `theme-auto-results.json` without adding screenshots.

`node tests/web/drawing.cjs <built-web-root> <output-dir>` checks the experimental
drawing grant editor with a synthetic API in four themes at two widths. It covers
viewers without either input grant, custom/preset lifetimes, save payloads,
new-admin defaults, explicit opt-out, and other new users remaining unprivileged.
It does not start Beam or write real accounts. Playwright must be available.

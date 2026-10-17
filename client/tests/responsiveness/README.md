# Responsiveness and update checks

Run these tests in an ASCII disposable checkout after generating `app/beamversion.h`
with `scripts/beam/update-version.ps1`. Use the same Qt and MSVC as the client.
Build `screen_switch.cpp` with C++17. Build `updates.pro`, `cancellation.pro`, and
`../settings/settings_test.pro` with qmake and nmake. Test runtime PATH needs the
Qt DLLs and the client's SDL2 DLL. The settings executable takes the absolute
production `app/gui` directory and supports `QT_QPA_PLATFORM=offscreen`.

* `screen_switch`: one request in flight, latest queued monitor, return to the
  original monitor, duplicate choice, failure and closing.
* `clipboard.cpp`: compile with C++17 (no Qt/SDL dependency). Production retry
  state with a scripted clipboard: frames/input can be dispatched between attempts,
  ten-attempt bounds, echo suppression, focus/disable cancellation, stale HTTP
  replies and tick rollover. It never reads or changes the Windows clipboard.
* `cancellation`: real loopback HTTP stalled for a physical switch; interruption
  finishes without waiting the normal five-second deadline. Other NvHTTP requests
  retain their normal behavior. Fixtures use no real account or certificate.
* `updates`: actual checker with scripted network replies; stable/preview selection,
  strict metadata and URL validation, final unread data, redirects, exact size/hash,
  atomic file writes, tampering, cancellation, paused traffic and retry bounds.
  Files and settings belong to a disposable portable directory; nothing is executed.
* Settings: production QML at 900×600, 640×480 and 480×360, no overlap/overflow,
  preference preservation and separate Full/Work profiles.
* `bar_performance.pro`: the Parsec-style session menu (launcher tile, menu with a side
  panel, icons and shortcut hints). Times 60 open-menu and launcher redraws per DPI
  (100–300%) at 1920×1440 and requires each to stay well within a 60 Hz frame.
  Only the font provider is substituted; no window, network or remote input is
  created. This measures CPU menu rendering, not stream FPS or WAN latency.
  Also checks that the closed launcher loads no menu font and can retain its
  texture until hover, size or expansion changes. Also checks separate clickable
  diagnostics rows and the 480×360 fallback within the window. Session forces an upload after
  renderer recreation and window resize; hiding/showing restores the image.
  `--layout-only` runs geometry/hit-testing separately from the hardware timing
  benchmark; the default benchmark retains its strict timing limits.

Hardware acceptance still requires a server with several physical monitors.
Connect, select 2 → 3 → 1 quickly, and verify the final image is monitor 1 without
disconnecting. Repeat over LAN and EasyTier, then close during a stalled request.
Also check a forbidden/disconnected monitor and a new session immediately after
closing. `display switch acknowledgement` measures the HTTP confirmation; it does
not measure the first displayed frame or input-to-photon latency. Video capture,
encoding, transport, decoding and pacing remain governed by the existing baseline.

* `decoder_cache.cpp`: remembered decoder/audio probe policy (fingerprint invalidation,
  no stored failures, damaged entries, bounded storage, audio endpoint keys). Plain
  `cl /std:c++17 /EHsc /W4`, also run in CI.

* `diagnostics.cpp`: bounded two-minute history, separate network/pacing/decode/host/
  render/event clues, static desktop and unknown data, startup/cooldown/report cap.
  Simulates 24 hours with no allocation or resource growth.
* `diagnostic_report.pro`: production mailbox/worker with concurrent publication,
  stale/null data, event handling versus idle wait, private temporary output,
  atomic JSON writes, retention and unrelated-file preservation. No live session.
  Reports contain interval averages and clues; these tests do not prove the cause
  of a user's stutter or replace real LAN/Wi-Fi and GPU measurements.
* `poll_wake.pro`: production idle-worker wait with timeout, coalesced refresh,
  a refresh pending before sleep, and 200 concurrent refresh/stop races. The
  ordinary three-second polling interval is preserved; no network is accessed.

* `computerfilter.pro`: production search proxy, live name/address/user changes, remembered
  ID address matching, filtered action indices, hidden-row deletion and model invariants.
  No network or saved accounts. Settings tests also render real cards with local fixtures,
  verify lazy context menus and ensure filtered Connect targets the original computer.

* `serverinfo.pro`: real NvComputer construction and comparison against NvHTTP's original
  scalar reader: Unicode/entities, missing and duplicate fields, nested/partial/malformed
  XML, permissions, session status, ports and unchanged display modes. No network or
  installed settings. Also prints alternating before/after scalar parsing benchmarks
  for short Beam-style replies and replies with forty display modes.

* `../network/feedback_worker.pro`: production congestion worker with scripted HTTP
  replies and deliberately offset statistics publication. Checks notification without
  waiting the unrelated one-second poll, no synthetic zero/duplicate intervals,
  exact cumulative deltas, a bounded minimum request interval, cancellation and legacy
  host fallback. No real network or credentials; this measures the control worker,
  not Wi-Fi recovery, displayed FPS or end-to-end video latency.

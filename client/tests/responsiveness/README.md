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
* `bar_performance.pro`: pass `BASELINE_DIR` with `baseline_beambar.cpp/.h`
  obtained from commit `e068dbc9`, replacing the class name `BeamBar` with
  `BeamBarBaseline` and the source include with `baseline_beambar.h`.
  Compare every output pixel and hit region at 320 size/DPI/hover/scroll/menu
  combinations, then alternate 80 full menu renders per implementation/DPI.
  Only the font provider is substituted; no window, network or remote input is
  created. This measures CPU menu rendering, not stream FPS or WAN latency.
  Also checks that the closed launcher loads no menu font and can retain its
  texture until hover, size or expansion changes. Session forces an upload after
  renderer recreation and window resize; hiding/showing restores the image.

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

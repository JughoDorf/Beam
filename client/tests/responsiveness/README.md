# Responsiveness and update checks

Run these tests in an ASCII disposable checkout after generating `app/beamversion.h`
with `scripts/beam/update-version.ps1`. Use the same Qt and MSVC as the client.
Build `screen_switch.cpp` with C++17. Build `updates.pro`, `cancellation.pro`, and
`../settings/settings_test.pro` with qmake and nmake. Test runtime PATH needs the
Qt DLLs and the client's SDL2 DLL. The settings executable takes the absolute
production `app/gui` directory and supports `QT_QPA_PLATFORM=offscreen`.

* `screen_switch`: one request in flight, latest queued monitor, return to the
  original monitor, duplicate choice, failure and closing.
* `cancellation`: real loopback HTTP stalled for a physical switch; interruption
  finishes without waiting the normal five-second deadline. Other NvHTTP requests
  retain their normal behavior. Fixtures use no real account or certificate.
* `updates`: actual checker with scripted network replies; stable/preview selection,
  strict metadata and URL validation, final unread data, redirects, exact size/hash,
  atomic file writes, tampering, cancellation, paused traffic and retry bounds.
  Files and settings belong to a disposable portable directory; nothing is executed.
* Settings: production QML at 900×600, 640×480 and 480×360, no overlap/overflow,
  preference preservation and separate Full/Work profiles.

Hardware acceptance still requires a server with several physical monitors.
Connect, select 2 → 3 → 1 quickly, and verify the final image is monitor 1 without
disconnecting. Repeat over LAN and EasyTier, then close during a stalled request.
Also check a forbidden/disconnected monitor and a new session immediately after
closing. `display switch acknowledgement` measures the HTTP confirmation; it does
not measure the first displayed frame or input-to-photon latency. Video capture,
encoding, transport, decoding and pacing remain governed by the existing baseline.

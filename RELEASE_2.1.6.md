# Windows server 2.1.2 and client 2.1.6 — application audio exclusion and a start-with-sound switch

Server: "Audio/Video → Application audio exclusion" (`beam_audio_exclude_app`, empty by
default) keeps one chosen executable and its child processes out of the stream while it
still plays locally. Choosing `Beam.exe` breaks the loop of two-way sessions (client playback
→ server capture → other PC → back). Any program can be chosen (Discord, Telegram, …).
It uses the documented WASAPI process loopback and needs Windows build 20348+ (Windows 11).
An empty setting is the unchanged Apollo endpoint capture; `audio.cpp` only gained an
opt-in dispatch, verified byte-for-byte by `client/tests/network/baseline_transport.py`.

While the application is not running the original capture is used; while it runs, all
playback devices except its process tree are captured. A normal-priority thread follows the
application once per second with one NtQuerySystemInformation call (~1.7 ms, about 2.5x cheaper
than Toolhelp plus OpenProcess); the critical-priority audio thread no longer scans processes
(the earlier draft blocked it for ~4 ms every second). Of several independent instances, the one
with an audio session is excluded; if several play at once, or the filter fails, audio pauses
instead of falling back to unprotected capture. `GET /api/audio-applications` (authenticated)
returns executable names and those playing audio; saving rejects paths, `#` and control
characters without touching the config file.

Client: a "Звук" switch next to view-only/stretch/BeamPiP starts the main session muted or
not (`beamstartaudio`, default on, shared by both profiles). Muted means audio is received
but never decoded or played, from the first packet; the Beam menu unmutes during the session
and the choice survives display switches and restreams. PiP and auxiliary windows stay silent.
The audio decoder, queue and SDL output are unchanged.

Validation (disposable loopback server on port 47000, own quiet tones, no PCM stored):
another program's audio reaches the client; a 150 ms burst plays once with nothing after
400 ms (no recirculation); a second sounding `Beam.exe` pauses audio (detected after ~0.75 s)
and audio returns after it exits; a silent second instance changes nothing; sound-off
clients receive audio and output silence; an excluded application started mid-stream is
excluded after 0.87 s and closing it restores the original capture; activation takes 4 ms.
Native test: excluded tree and child suppressed ~4000x, other audio intact, 2/6/8 channels,
no handle growth over restarts and 100 failed starts; snapshot matches Toolhelp for all
processes and the SDK struct layout. API: anonymous 401, six invalid values refused with the
config unchanged. Settings UI at 640–1280 px and scale 1/1.5/2 without overlap. Cost of the
enabled filter: about 1% of one core (Windows process-loopback engine +17 Mcyc/s, plus the
watcher); no cost when the setting is empty. Installers: payload equals stage and the tested
binaries, versions 2.1.2/2.1.6, no private files.

Limits: during the first second after the application starts its audio may still be streamed;
one application at a time; no exclusion on Windows 10, where turning "Звук" off on one side
(or a different output device for the client) breaks the loop. Unmuting from the in-session
menu was not automated (it would inject keys into the desktop). The complete freeze of the
remote PC reported with two-way sessions is still unexplained; this release does not claim to
fix it — the read-only diagnostics package is still needed. Local test artifacts only: the
website and public releases are not updated.

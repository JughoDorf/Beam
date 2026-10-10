# Windows client 2.1.2: faster connection

Server 2.1.0 and Android 0.4.0 are unchanged. Local test build until published.

- Before every stream Moonlight creates hidden test decoders and opens the audio device once to
  validate the settings (on the test laptop 0.72 s). Beam 2.1.2 remembers successful results for the
  same system: Beam version, Windows build, GPUs with driver versions, displays with position,
  rotation and HDR state, the default playback endpoint and its mix format, plus the decoder,
  renderer, codec, resolution and frame rate of the probe. The hidden test window is created only
  when something has to be probed.
- Any change of that fingerprint drops all entries. Failed probes and stereo fallbacks are never
  remembered. Damaged entries are probed again. If the real stream decoder differs from the
  remembered one (hardware vs software) or cannot be created, the entries are cleared and the next
  connection probes everything as before. `BEAM_DECODER_CACHE=0` restores the original behaviour.
- The stream decoder, renderer, audio renderer, codecs, FEC, pacing and queues are unchanged; the
  real decoder and audio device are still created for every stream.

Measured on the disposable loopback fixture (i7-13700H, QuickSync host encode, RTX 4060 decode,
one monitor), client 2.1.1 vs 2.1.2 alternating ABBA, 16 repeat connections each:

| | 2.1.1 | 2.1.2 |
| --- | ---: | ---: |
| Settings validation before /launch | 720 ms | 83 ms |
| Client start to first video packet | 2811 ms | 2143 ms |
| First connection with an empty cache | 728 ms | 725 ms |

H.264 1080p120 with a moving test pattern, three runs each: 118.0–118.3 rendered FPS on both,
identical decoder/renderer/stream configuration lines, equal CPU cycles. Robustness on the real
client: filled cache, damaged entries, changed fingerprint, forced hardware/software mismatch and
`BEAM_DECODER_CACHE=0` all streamed; the mismatch was detected and the next connection re-probed.

The measured gain applies to repeat connections; hardware acceptance on other GPUs, monitors and
networks remains with the owner. Tests: `client/tests/responsiveness/decoder_cache.cpp` (CI) and
`work/beam2/perf-2026-10-10` (`run-decoder-cache.py`, `check-decoder-cache.py`,
`check-decoder-mismatch.py`, `check-stream-212.py`).

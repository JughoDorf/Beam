#include "src/beam/encoder_capabilities.h"
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace capabilities = beam::encoder_capabilities;
using snapshot_t = capabilities::snapshot_t;

const snapshot_t hardware {3, 3, true, {true, false, true}, true};
const snapshot_t fallback {1, 2, false, {false, true, false}, false};

void check_every_snapshot() {
  // Each mode combination and every combination of the five boolean fields round-trip.
  for (int hevc = 0; hevc < 4; ++hevc) {
    for (int av1 = 0; av1 < 4; ++av1) {
      for (int mask = 0; mask < 32; ++mask) {
        const snapshot_t candidate {hevc, av1, bool(mask & 1),
                                    {bool(mask & 2), bool(mask & 4), bool(mask & 8)}, bool(mask & 16)};
        capabilities::publication_t published {candidate};
        assert(published.load() == candidate);
        published.publish_after_probe(-1, hardware);
        assert(published.load() == candidate);
        published.publish_after_probe(503, fallback);
        assert(published.load() == candidate);
        published.publish_after_probe(0, hardware);
        assert(published.load() == hardware);
      }
    }
  }
}

void check_readers_do_not_wait_for_probe(bool success) {
  capabilities::publication_t published {hardware};
  std::mutex probe_lock;
  std::mutex state_lock;
  std::condition_variable changed;
  bool started = false;
  bool finish_probe = false;
  std::thread probe([&] {
    // Simulate the complete hardware probe holding its own lock, with intermediate values.
    std::lock_guard probe_guard {probe_lock};
    auto candidate = hardware;
    candidate.hevc_mode = 0;
    candidate.av1_mode = 0;
    candidate.independent_displays = false;
    {
      std::unique_lock lock {state_lock};
      started = true;
      changed.notify_all();
      changed.wait(lock, [&] { return finish_probe; });
    }
    candidate = fallback;
    published.publish_after_probe(success ? 0 : -1, candidate);
  });
  {
    std::unique_lock lock {state_lock};
    changed.wait(lock, [&] { return started; });
  }
  // Reads must finish before we let the probe finish. They retain codec/HDR/PiP metadata.
  for (int i = 0; i < 10000; ++i) {
    assert(published.load() == hardware);
  }
  {
    std::lock_guard lock {state_lock};
    finish_probe = true;
  }
  changed.notify_all();
  probe.join();
  assert(published.load() == (success ? fallback : hardware));
  // An ordinary successful re-probe after either outcome also updates the advertisement.
  published.publish_after_probe(0, hardware);
  assert(published.load() == hardware);
}

void check_concurrent_readers_see_complete_snapshots() {
  capabilities::publication_t published {hardware};
  std::atomic<bool> start {false};
  std::atomic<bool> stop {false};
  std::atomic<unsigned int> ready {};
  std::atomic<unsigned int> reads {};
  std::vector<std::thread> readers;
  for (int i = 0; i < 4; ++i) {
    readers.emplace_back([&] {
      ready.fetch_add(1);
      while (!start.load()) {
        std::this_thread::yield();
      }
      do {
        const auto snapshot = published.load();
        assert(snapshot == hardware || snapshot == fallback);
        reads.fetch_add(1, std::memory_order_relaxed);
      } while (!stop.load());
    });
  }
  while (ready.load() != readers.size()) {
    std::this_thread::yield();
  }
  start = true;
  while (reads.load() < readers.size()) {
    std::this_thread::yield();
  }
  for (int i = 0; i < 200000; ++i) {
    published.publish_after_probe(0, (i & 1) ? hardware : fallback);
    published.publish_after_probe(-1, {});  // A failed probe never exposes its partial values.
  }
  stop = true;
  for (auto &reader : readers) {
    reader.join();
  }
  assert(reads.load() >= readers.size());
}

struct recovery_result_t {
  int probes {};
  int raised_sessions {};
};

recovery_result_t recover_independent_launch(bool authorized, bool required_args, int probe_result,
                                           const snapshot_t &recovered, bool channel_valid = true) {
  capabilities::publication_t published;
  published.publish_after_probe(0, hardware);  // The startup probe found a parallel encoder.
  published.publish_after_probe(-1, {});  // The ahead probe failed and no encoder is selected.
  bool actual_parallel = false;
  const capabilities::independent_launch_t launch {true, channel_valid, published.load()};
  recovery_result_t result;
  if (!launch.preflight_allowed() || !authorized || !required_args) {
    return result;
  }
  // The existing launch path probes only after the account, screen and arguments are allowed.
  ++result.probes;
  published.publish_after_probe(probe_result, recovered);
  if (probe_result) {
    assert(published.load() == hardware);
    return result;
  }
  actual_parallel = recovered.independent_displays;
  if (!launch.stream_allowed(actual_parallel)) {
    return result;
  }
  ++result.raised_sessions;
  return result;
}

void check_independent_launch_recovery() {
  const auto parallel = recover_independent_launch(true, true, 0, hardware);
  assert(parallel.probes == 1 && parallel.raised_sessions == 1);
  // Old advertised support must not allow a newly selected serial encoder to raise RTSP.
  const auto serial = recover_independent_launch(true, true, 0, fallback);
  assert(serial.probes == 1 && serial.raised_sessions == 0);
  const auto failed = recover_independent_launch(true, true, -1, hardware);
  assert(failed.probes == 1 && failed.raised_sessions == 0);
  for (const auto result : {recover_independent_launch(false, true, 0, hardware),
                            recover_independent_launch(true, false, 0, hardware),
                            recover_independent_launch(true, true, 0, hardware, false)}) {
    assert(result.probes == 0 && result.raised_sessions == 0);
  }
  // An unavailable advertisement cannot attempt an independent launch; regular streams remain allowed.
  const capabilities::independent_launch_t unavailable {true, true, fallback};
  assert(!unavailable.preflight_allowed() && !unavailable.stream_allowed(true));
  const capabilities::independent_launch_t regular {false, false, fallback};
  assert(regular.preflight_allowed() && regular.stream_allowed(false));
}

int main() {
  check_every_snapshot();
  check_readers_do_not_wait_for_probe(false);
  check_readers_do_not_wait_for_probe(true);
  check_concurrent_readers_see_complete_snapshots();
  check_independent_launch_recovery();
  std::cout << "PASS: 512 complete capability snapshots, nonblocking polling during held probes, "
               "failure preservation, four readers during 200000 publications and independent launch recovery\n";
}

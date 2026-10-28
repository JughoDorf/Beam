#include "src/beam/network_adaptation.h"
#include <atomic>
#include <cstdio>
#include <stdexcept>
#include <thread>

static void require(bool value, const char *reason) {
  if (!value) throw std::runtime_error(reason);
}

static void observer() {
  beam::network::encoded_rate_t rate;
  require(!rate.unresponsive(20000, 60000, 0), "empty measurement is not congestion");
  for (uint64_t t = 0; t < 2000; t += 100) {
    rate.observe(500000, 20000, t); // 40 Mbps measured against 20 Mbps requested.
    require(!rate.unresponsive(20000, 60000, t), "reset has two seconds to settle");
  }
  rate.observe(500000, 20000, 2000);
  require(rate.read().kbps == 40000, "measurement uses encoded bytes and elapsed milliseconds");
  require(rate.unresponsive(20000, 60000, 2000), "fresh measured overshoot after a cut is recognized");
  require(!rate.unresponsive(20000, 20000, 2000), "a nominal fixed-rate stream cannot trigger fallback");
  require(!rate.unresponsive(15000, 60000, 2000), "measurement of an old target is not reused");
  require(!rate.unresponsive(20000, 60000, 4501), "old output measurements expire");
  require(!rate.unresponsive(20000, 60000, 1999), "backwards feedback clock is rejected");
  rate.observe(500000, 10000, 2100);
  require(rate.read().at == 0, "an encoder reset clears the previous measurement immediately");
  rate.observe(500000, 10000, 9000);
  require(rate.read().at == 0, "a long capture pause restarts settling");
  rate.observe(500000, 10000, 8000);
  require(rate.read().at == 0, "backwards encoder clock restarts measurement");

  beam::network::encoded_rate_t bounded;
  for (uint64_t t = 0; t <= 5000; t += 100) bounded.observe(287500, 20000, t); // 23 Mbps = 115%.
  require(!bounded.unresponsive(20000, 60000, 5000), "tolerance boundary is not persistent overshoot");
}

static void state_cases() {
  using beam::network::state_t;
  const auto run = [](int actual_kbps, int lost, bool observe, bool enabled, bool guard = true) {
    state_t state(80000, 120, 20, 192, "overshoot-test", guard);
    state.backend = enabled ? 1 : -1;
    state.applied_kbps = 62988;
    require(!state.observing_output(), "an initial nominal stream does no output sampling");
    for (uint64_t t = 0; t <= 10000; t += 100) {
      if (observe && state.observing_output()) state.encoded_rate.observe(uint64_t(actual_kbps) * 100 / 8,
                                                                         state.applied_kbps.load(), t);
      if (t % 1000 == 0) {
        state.feedback({1, t < 6000 ? 120 : 120 - lost, t < 6000 ? 0 : lost, 1000, false}, t);
        if (state.target_kbps > 0) state.applied_kbps = state.target_kbps.load();
      }
    }
    return state.frame_limit_fps.load();
  };
  require(run(80000, 20, true, true) == 60, "persistent overshoot and moderate loss cap raw frames before the bitrate floor");
  require(run(30000, 20, true, true) == 0, "a compliant encoder keeps ordinary bitrate adaptation");
  require(run(80000, 0, true, true) == 0, "overshoot alone cannot reduce FPS on a healthy link");
  require(run(80000, 1, true, true) == 0, "rare frame loss is not enough evidence");
  require(run(80000, 20, false, true) == 0, "absence of output observations preserves R11 behavior");
  require(run(80000, 20, true, false) == 0, "disabled adaptation remains the original media path");
  require(run(80000, 20, true, true, false) == 0, "advanced guard-off switch retains the R11 comparison path");

  beam::network::cadence_controller_t single(120);
  single.update(100, 20, false, 0, true);
  single.update(120, 0, false, 1000, true);
  require(single.limit() == 0, "one lossy interval cannot cap FPS");
  single.update(100, 20, false, 2000, true);
  single.update(100, 20, false, 3000, true);
  require(single.limit() == 60, "two persistent measured intervals activate the existing fallback");
  for (uint64_t t = 4000; t <= 180000; t += 1000) single.update(single.limit() ? single.limit() : 120, 0, false, t);
  require(single.limit() == 0, "healthy capacity restores the requested FPS");
}

static void concurrent() {
  beam::network::encoded_rate_t rate;
  std::atomic<bool> done {false};
  std::thread encoder([&] {
    for (uint64_t t = 0; t < 2000000; t += 100) rate.observe(500000, (t / 10000) % 2 ? 20000 : 10000, t);
    done = true;
  });
  while (!done) {
    const auto s = rate.read();
    require((s.at == 0 && s.kbps == 0 && s.target == 0) ||
            (s.at > 0 && s.kbps == 40000 && (s.target == 10000 || s.target == 20000)),
            "HTTP snapshots are consistent without blocking the encoder");
  }
  encoder.join();
}

int main() {
  observer(); state_cases(); concurrent();
  std::puts("PASS: measured encoder output, settling, stale/reset snapshots, congestion corroboration, disabled path and recovery");
}

#include "src/beam/login_attempts.h"
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

using beam::users::login_attempts_t;
static void require(bool ok, const char *reason) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", reason); std::exit(1); }
}

int main() {
  using namespace std::chrono_literals;
  const auto start = login_attempts_t::clock::time_point {};
  login_attempts_t attempts;
  for (int i = 0; i < 5; ++i) require(attempts.start("admin", "first", start), "five name attempts allowed");
  require(!attempts.start("admin", "second", start), "name limit survives a change of address");
  for (int i = 0; i < 5; ++i) require(attempts.start("user" + std::to_string(i), "first", start), "ten address attempts allowed");
  require(!attempts.start("fresh", "first", start), "address limit survives a change of name");
  require(!attempts.start("admin", "second", start + 5min), "window boundary retains existing limit");
  require(attempts.start("admin", "second", start + 5min + 1ms), "expired name history permits another attempt");
  require(attempts.start("admin", "second", start + 5min + 31s), "later sweep retains a fresh key");
  require(attempts.names() == 1 && attempts.addresses() == 1, "unrelated expired keys are removed too");
  attempts.succeeded("admin", "second");
  require(attempts.names() == 0 && attempts.addresses() == 0, "successful login removes matching histories");

  login_attempts_t full;
  for (std::size_t i = 0; i < login_attempts_t::max_keys; ++i) {
    require(full.start("name" + std::to_string(i), "address" + std::to_string(i), start), "fill bounded map");
  }
  require(!full.start("new", "new", start), "full map refuses new keys instead of evicting active limits");
  for (int i = 1; i < 5; ++i) require(full.start("name0", "address0", start), "existing key works at capacity");
  require(!full.start("name0", "address0", start), "full map retains existing name protection");
  require(full.names() == login_attempts_t::max_keys && full.addresses() == login_attempts_t::max_keys, "memory remains bounded");
  require(full.start("new", "new", start + 5min + 1ms), "full map recovers when old entries expire");
  require(full.names() == 1 && full.addresses() == 1, "expired full map is reclaimed");

  login_attempts_t repeated;
  for (int round = 0; round < 50; ++round) {
    const auto now = start + 6min * round;
    for (int i = 0; i < 100; ++i) {
      const auto key = std::to_string(round * 100 + i);
      require(repeated.start(key, key, now), "distinct names across long server uptime");
    }
    require(repeated.names() == 100 && repeated.addresses() == 100, "expired histories do not accumulate between windows");
  }
  require(!repeated.start(std::string(65, 'n'), "address", start), "oversized name does not allocate a map key");
  require(!repeated.start("name", std::string(129, 'a'), start), "oversized address does not allocate a map key");

  login_attempts_t concurrent;
  std::mutex mutex;
  int accepted = 0;
  std::vector<std::thread> threads;
  for (int i = 0; i < 32; ++i) threads.emplace_back([&] {
    std::lock_guard lock(mutex);
    if (concurrent.start("admin", "address", start)) ++accepted;
  });
  for (auto &thread : threads) thread.join();
  require(accepted == 5, "check and reservation under one lock retain the name limit");
  std::puts("PASS: login limits, expiry, bounded histories, long uptime and concurrent reservation");
}

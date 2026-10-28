/** Read-only measurement on the encoder owner; no media queues or allocations. */
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>

namespace beam::network {
  class encoded_rate_t {
  public:
    struct sample_t {
      uint64_t at = 0;
      int kbps = 0, target = 0;
    };

    // Called only by the encoder thread, after obtaining an encoded packet.
    void observe(uint64_t bytes, int target, uint64_t now) {
      if (!started_ || target != target_ || now < last_ || now - last_ > 3000) {
        started_ = true;
        target_ = target;
        start_ = changed_ = last_ = now;
        bytes_ = 0;
        publish({});
        return;
      }
      last_ = now;
      bytes_ = std::min<uint64_t>(bytes_ + std::min<uint64_t>(bytes, 1000000000), 10000000000ull);
      const auto elapsed = now - start_;
      if (elapsed < 1000) return;
      // Discard reset transients: a rate change gets two seconds to settle.
      if (target > 0 && now - changed_ >= 2000) {
        publish({now, int(std::min<uint64_t>(10000000, bytes_ * 8 / elapsed)), target});
      }
      start_ = now;
      bytes_ = 0;
    }

    sample_t read() const {
      // Bounded retry; HTTP feedback cannot make an encoder wait or vice versa.
      // All fields are atomic, including an unsuccessful concurrent snapshot.
      for (int attempt = 0; attempt < 3; ++attempt) {
        const auto before = sequence_.load();
        if (before & 1) continue;
        const auto packed = packed_.load();
        const sample_t value {at_.load(), int(packed >> 32), int(uint32_t(packed))};
        if (before == sequence_.load()) return value;
      }
      return {};
    }

    bool unresponsive(int applied, int nominal, uint64_t now) const {
      const auto value = read();
      // A healthy fixed-rate stream, old measurements, a fresh reset, or a
      // single large keyframe cannot on their own enable the cadence fallback.
      return applied > 0 && int64_t(applied) * 10 <= int64_t(nominal) * 9 &&
             value.target == applied && value.at && now >= value.at && now - value.at <= 2500 &&
             value.kbps > std::max<int64_t>(int64_t(applied) * 115 / 100, int64_t(applied) + 1000);
    }

  private:
    void publish(sample_t value) {
      ++sequence_;
      packed_.store((uint64_t(uint32_t(value.kbps)) << 32) | uint32_t(value.target));
      at_.store(value.at);
      ++sequence_;
    }
    static_assert(std::atomic<uint64_t>::is_always_lock_free, "Encoder observer must not take a lock");
    std::atomic<uint64_t> sequence_ {0}, packed_ {0}, at_ {0};
    uint64_t start_ = 0, changed_ = 0, last_ = 0, bytes_ = 0;
    int target_ = 0;
    bool started_ = false;
  };
}

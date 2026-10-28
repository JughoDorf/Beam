/** Emergency raw-frame admission after the bitrate floor or measured encoder overshoot.
 * No encoded packets, references, FEC or media queues are dropped/modified. */
#pragma once
#include <algorithm>
#include <cstdint>

namespace beam::network {
  class cadence_controller_t {
  public:
    explicit cadence_controller_t(int fps) : ceiling_(std::clamp(fps, 1, 1000)), floor_(std::min(15, ceiling_)) {}

    void update(int received, int lost, bool at_floor, uint64_t now, bool rate_unresponsive = false) {
      if (started_ && now <= last_) return;
      const auto elapsed = started_ ? now - last_ : 0;
      received = std::clamp(received, 0, 100000);
      lost = std::clamp(lost, 0, 100000);
      if (started_ && elapsed < 750) {
        pending_received_ = std::min(1000000, pending_received_ + received);
        pending_lost_ = std::min(1000000, pending_lost_ + lost);
        return;
      }
      if (elapsed <= 6000) { received += pending_received_; lost += pending_lost_; }
      pending_received_ = pending_lost_ = 0;
      last_ = now; started_ = true;
      if (elapsed > 6000) {
        cancel_probe(now);  // Missing reports do not certify a probe.
        heavy_ = 0; healthy_ = 0;
        hold_until_ = now + 15000;
      }
      const int total = received + lost;
      const bool evidence = total >= (limit_ ? 8 : 20);
      const bool heavy = evidence && int64_t(lost) * 100 >= int64_t(total) * (rate_unresponsive ? 8 : 50);
      const bool failed_probe = probing_ && evidence && int64_t(lost) * 100 >= int64_t(total) * 8;
      if (failed_probe) {
        limit_ = safe_; probing_ = false; healthy_ = probe_good_ = 0; heavy_ = 0;
        failures_ = std::min(3u, failures_ + 1);
        hold_until_ = now + std::min<uint64_t>(60000, 15000ull << std::min(failures_, 2u));
        changed_ = now;
        return;
      }
      if ((at_floor || rate_unresponsive) && heavy) {
        healthy_ = 0;
        if (++heavy_ >= 2 && (!limit_ || now - changed_ >= 1000)) {
          const int next = std::max(floor_, (limit_ ? limit_ : ceiling_) / 2);
          if (next < (limit_ ? limit_ : ceiling_)) {
            limit_ = safe_ = next; changed_ = now;
            hold_until_ = now + 15000; probing_ = false; probe_good_ = 0;
          }
          heavy_ = 0;
        }
        return;
      }
      heavy_ = 0;
      if (total < 8 || elapsed > 6000) { cancel_probe(now); healthy_ = 0; return; }
      const auto credited = std::min<uint64_t>(elapsed, 2500);
      // An isolated missing frame should delay recovery, not hold a recovered
      // Wi-Fi stream below its requested FPS forever. It earns no healthy time
      // and removes one interval of credit. Sustained >=8% loss resets credit.
      // Every actual upward step still needs five consecutive healthy seconds.
      if (lost > 0) {
        healthy_ = int64_t(lost) * 100 >= int64_t(total) * 8 || healthy_ <= credited ? 0 : healthy_ - credited;
        probe_good_ = 0;
        if (probing_ && now - changed_ >= 10000) cancel_probe(now);
        return;
      }
      healthy_ = std::min<uint64_t>(60000, healthy_ + credited);
      if (!limit_) return;
      if (probing_) {
        probe_good_ += credited;
        if (probe_good_ < 5000) {
          if (now - changed_ >= 10000) cancel_probe(now);
          return;
        }
        safe_ = limit_; probing_ = false;
        if (limit_ >= ceiling_) { limit_ = safe_ = 0; failures_ = 0; return; }
      }
      if (!probing_ && healthy_ >= 15000 && now >= hold_until_ && now - changed_ >= 5000) {
        safe_ = limit_;
        limit_ = std::min(ceiling_, limit_ + std::max(5, limit_ / 5));
        probing_ = true; changed_ = now; probe_good_ = 0;
      }
    }

    int limit() const { return limit_; }  ///< Zero preserves the original admission path.

  private:
    void cancel_probe(uint64_t now) {
      if (!probing_) return;
      limit_ = safe_; probing_ = false; healthy_ = probe_good_ = 0;
      changed_ = now; hold_until_ = now + 15000;
    }
    int ceiling_, floor_, limit_ = 0, safe_ = 0;
    int pending_received_ = 0, pending_lost_ = 0;
    unsigned heavy_ = 0, failures_ = 0;
    uint64_t last_ = 0, changed_ = 0, healthy_ = 0, hold_until_ = 0, probe_good_ = 0;
    bool started_ = false, probing_ = false;
  };

  /** Encoder-owner only. The deadline never queues frames or accumulates a burst
   * after a late capture. Quarter-period tolerance matches existing admission. */
  class frame_admission_t {
  public:
    bool ready(uint64_t now_ns, int fps) {
      if (fps != fps_) { fps_ = fps; armed_ = false; }
      if (fps <= 0) { armed_ = false; return true; }
      period_ = 1000000000ull / unsigned(std::clamp(fps, 1, 1000));
      return !armed_ || now_ns >= next_ || next_ - now_ns <= period_ / 4;
    }
    void sent(uint64_t now_ns) {
      if (fps_ <= 0) return;
      if (!armed_ || (now_ns >= next_ && now_ns - next_ >= period_)) next_ = now_ns + period_;
      else next_ += period_;
      armed_ = true;
    }
  private:
    int fps_ = 0;
    uint64_t period_ = 0, next_ = 0;
    bool armed_ = false;
  };
}

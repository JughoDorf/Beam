/** Emergency raw-frame admission after the bitrate floor or measured encoder overshoot.
 * No encoded packets, references, FEC or media queues are dropped/modified. */
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#ifdef BEAM_RUST_NETWORK
  #include <limits>
  #include "beam_netcore.h"
#endif

namespace beam::network {
  /** Keep one pending recovery request when repeated IDRs would overload the link. */
  class cpp_keyframe_recovery_t {
  public:
    using clock = std::chrono::steady_clock;

    void request() { pending_ = true; }
    bool pending() const { return pending_; }
    bool ready(clock::time_point now) const { return pending_ && now >= next_; }

    void submitted(clock::time_point now) {
      pending_ = false;
      next_ = now + std::chrono::milliseconds(150);
    }

  private:
    bool pending_ = false;
    clock::time_point next_ = clock::time_point::min();
  };

  class cadence_controller_t {
  public:
    explicit cadence_controller_t(int fps) : ceiling_(std::clamp(fps, 1, 1000)), floor_(std::min(15, ceiling_)) {}

    void update(int received, int lost, bool at_floor, uint64_t now, bool rate_unresponsive = false, bool at_minimum_budget = false, bool allow_probe = true) {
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
      if (rate_unresponsive || elapsed > 6000) confirmed_probes_ = 0;
      if (elapsed > 6000) {
        cancel_probe(now);  // Missing reports do not certify a probe.
        heavy_ = 0; healthy_ = 0;
        hold_until_ = now + 15000;
      }
      const int total = received + lost;
      const int evidence = limit_ == 10 ? 7 : 8;
      const bool enough_frames = total >= (limit_ ? evidence : 20);
      const bool emergency_step = at_minimum_budget && limit_ == 15;
      if (emergency_step != minimum_budget_step_) { minimum_budget_step_ = emergency_step; heavy_ = 0; }
      const int heavy_threshold = rate_unresponsive && !emergency_step ? 8 : at_floor && limit_ > 0 ? 30 : 50;
      const bool heavy = enough_frames && int64_t(lost) * 100 >= int64_t(total) * heavy_threshold;
      const bool failed_probe = probing_ && enough_frames && int64_t(lost) * 100 >= int64_t(total) * 8;
      if (failed_probe) {
        limit_ = safe_; probing_ = false; healthy_ = probe_good_ = 0; heavy_ = 0;
        encoder_backoff_ = false;
        failures_ = std::min(3u, failures_ + 1);
        confirmed_probes_ = 0;
        const auto retry = at_floor && safe_ <= 25 && failures_ == 1 ?
          8000u : std::min<uint64_t>(60000, 15000ull << std::min(failures_, 2u));
        hold_until_ = now + retry;
        changed_ = now;
        return;
      }
      if ((at_floor || rate_unresponsive) && heavy) {
        healthy_ = 0;
        if (++heavy_ >= 2 && (!limit_ || now - changed_ >= 1000)) {
          const int current = limit_ ? limit_ : ceiling_;
          const int next = emergency_step ? 10 : std::max(floor_, at_floor && limit_ > 0 && current <= 30 ? current * 2 / 3 : current / 2);
          if (next < current) {
            limit_ = safe_ = next; changed_ = now;
          confirmed_probes_ = 0;
            // A temporary encoder overshoot above the bitrate floor can clear
            // once reconfiguration settles. Retain the slower recovery at the
            // floor and after a failed FPS probe.
            encoder_backoff_ = !at_floor && failures_ == 0;
            hold_until_ = now + (encoder_backoff_ ? 8000 : 15000);
            probing_ = false; probe_good_ = 0;
          }
          heavy_ = 0;
        }
        return;
      }
      heavy_ = 0;
      if (total < evidence || elapsed > 6000) { cancel_probe(now); healthy_ = 0; return; }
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
        if (failures_ && !rate_unresponsive) confirmed_probes_ = std::min(2u, confirmed_probes_ + 1);
        if (limit_ >= ceiling_) { limit_ = safe_ = 0; failures_ = confirmed_probes_ = 0; return; }
        if (limit_ >= 30) return;  // Yield one report after confirming a usable interactive rate.
      }
      const bool short_retry = at_floor && limit_ <= 25 && failures_ == 1;
      const auto recovery_ms = short_retry || (encoder_backoff_ && !rate_unresponsive) ? 8000u : 15000u;
      if (allow_probe && !probing_ && healthy_ >= recovery_ms && now >= hold_until_ && now - changed_ >= 5000) {
        safe_ = limit_;
        const bool cautious = at_floor && limit_ < 30 && failures_ && confirmed_probes_ < 2;
        const int step = cautious ?
          std::max(2, limit_ / 10) : std::max(5, limit_ / 5);
        limit_ = std::min(ceiling_, limit_ + step);
        probing_ = true; changed_ = now; probe_good_ = 0;
      }
    }

    int limit() const { return limit_; }  ///< Zero preserves the original admission path.

    bool can_probe_bitrate(uint64_t now) const {
      return !probing_ && (!limit_ || limit_ >= 30 || (failures_ && now < hold_until_));
    }

  private:
    void cancel_probe(uint64_t now) {
      if (!probing_) return;
      limit_ = safe_; probing_ = false; healthy_ = probe_good_ = 0;
      encoder_backoff_ = false;
      confirmed_probes_ = 0;
      changed_ = now; hold_until_ = now + 15000;
    }
    int ceiling_, floor_, limit_ = 0, safe_ = 0;
    int pending_received_ = 0, pending_lost_ = 0;
    unsigned heavy_ = 0, failures_ = 0, confirmed_probes_ = 0;
    uint64_t last_ = 0, changed_ = 0, healthy_ = 0, hold_until_ = 0, probe_good_ = 0;
    bool started_ = false, probing_ = false, encoder_backoff_ = false, minimum_budget_step_ = false;
  };

  /** Encoder-owner only. The deadline never queues frames or accumulates a burst
   * after a late capture. Quarter-period tolerance matches existing admission. */
  class cpp_frame_admission_t {
  public:
    uint64_t wait_ns(uint64_t now_ns, int fps) {
      if (fps != fps_) { fps_ = fps; armed_ = false; }
      if (fps <= 0) { armed_ = false; return 0; }
      period_ = 1000000000ull / unsigned(std::clamp(fps, 1, 1000));
      if (!armed_ || now_ns >= next_ || next_ - now_ns <= period_ / 4) return 0;
      return next_ - now_ns - period_ / 4;
    }
    bool ready(uint64_t now_ns, int fps) { return wait_ns(now_ns, fps) == 0; }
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

#ifdef BEAM_RUST_NETWORK
  static_assert(sizeof(BeamNetFrameAdmission) == 24 && sizeof(BeamNetKeyframeRecovery) == 16);

  class frame_admission_t {
  public:
    uint64_t wait_ns(uint64_t now_ns, int fps) {
      // The normal unlimited path needs neither a clock nor an FFI call.
      if (fps <= 0) {
        if (state_.fps != 0) state_ = {};
        return 0;
      }
      return beam_net_frame_admission_wait_ns(&state_, now_ns, fps);
    }
    bool ready(uint64_t now_ns, int fps) { return wait_ns(now_ns, fps) == 0; }

    void sent(uint64_t now_ns) {
      if (state_.fps > 0) beam_net_frame_admission_sent(&state_, now_ns);
    }

  private:
    BeamNetFrameAdmission state_ {};
  };

  class keyframe_recovery_t {
  public:
    using clock = std::chrono::steady_clock;

    void request() { state_.pending = 1; }
    bool pending() const { return state_.pending != 0; }
    bool ready(clock::time_point now) const {
      return beam_net_keyframe_ready(&state_, std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count()) != 0;
    }
    void submitted(clock::time_point now) {
      beam_net_keyframe_submitted(&state_, std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
    }

  private:
    BeamNetKeyframeRecovery state_ {std::numeric_limits<int64_t>::min(), 0, 0};
  };
#else
  using frame_admission_t = cpp_frame_admission_t;
  using keyframe_recovery_t = cpp_keyframe_recovery_t;
#endif
}

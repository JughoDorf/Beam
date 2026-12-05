/**
 * @file src/beam/network_adaptation.h
 * @brief Per-stream congestion feedback. No video queues, FEC or pacing changes.
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include "network_cadence.h"
#include "encoded_rate.h"
#ifdef BEAM_RUST_NETWORK
#include <memory>
#include "beam_netcore.h"
#endif

namespace beam::network {
  inline constexpr int PolicyRevision = 22;
  struct sample_t {
    int rtt_ms = 0;
    int received_frames = 0;
    int lost_frames = 0;  ///< Unrecoverable video frames, not UDP packet losses.
    int decode_us = 0;
    bool poor = false;
    int spread_ms = 0;
    int packet_loss_permille = -1;
  };

  inline int normalize_ceiling(int budget_kbps) {
    return budget_kbps > 0 ? std::min(budget_kbps, 1000000) : 1000;
  }

  inline int normalize_initial(int ceiling, int initial) {
    return initial > 0 ? std::min(ceiling, initial) : ceiling;
  }

  struct stream_target_t {
    int budget_kbps;
    int limit_fps;
  };

  /** Pure policy; owner supplies a monotonic clock. Unknown, idle and decoder-bound
   * intervals cannot initiate a reduction. The requested quality is the ceiling. */
  class cpp_controller_t {
  public:
    explicit cpp_controller_t(int ceiling_kbps, int fps, bool quality_guard = false, int initial_kbps = 0) :
        ceiling_(normalize_ceiling(ceiling_kbps)),
        floor_(std::min(ceiling_, 2000)), current_(normalize_initial(ceiling_, initial_kbps)), fps_(std::max(1, fps)), quality_guard_(quality_guard), cadence_(fps) {}

    int update(sample_t s, uint64_t now_ms, bool allow_recovery = true, int fps_limit = 0) {
      if (started_ && now_ms <= last_sample_) return current_;
      const auto elapsed = started_ ? now_ms - last_sample_ : 0;
      if (started_ && elapsed < 750) {
        // HTTP can acknowledge two observations less than 750 ms apart (e.g.
        // variable RTT on Android). Bound decision frequency, not the evidence:
        // the client has already advanced its cumulative counters after 200 OK.
        pending_received_ = std::min(1000000, pending_received_ + std::clamp(s.received_frames, 0, 100000));
        pending_lost_ = std::min(1000000, pending_lost_ + std::clamp(s.lost_frames, 0, 100000));
        return current_;
      }
      if (elapsed <= 6000) {
        s.received_frames += pending_received_;
        s.lost_frames += pending_lost_;
      }
      pending_received_ = pending_lost_ = 0;
      if (!started_) { started_ = true; start_ = now_ms; }
      last_sample_ = now_ms;
      if (elapsed > 6000) {
        cancel_probe(now_ms);
        bad_ = severe_ = narrow_loss_ = 0; good_ = 0; warm_until_ = now_ms + 3000;
      }

      // A bounded rolling minimum can learn a genuinely longer route. A lifetime
      // minimum would otherwise hold a healthy VPN/P2P route at reduced quality forever.
      observe_rtt(s.rtt_ms, now_ms, elapsed > 6000);
      const int total = std::max(0, s.received_frames) + std::max(0, s.lost_frames);
      // A negotiated 5/10/15 FPS stream cannot produce twenty observations per
      // second. Keep the original guard for higher rates, but do not make actual
      // losses invisible on intentionally low-FPS sessions.
      int evidence = std::min(20, fps_);
      if (fps_limit > 0) evidence = std::min(evidence, std::max(1, fps_limit * 3 / 4));
      const bool active = total >= std::min(8, evidence);
      if (!active) { cancel_probe(now_ms); bad_ = severe_ = narrow_loss_ = 0; good_ = 0; return current_; }
      const bool loss = total >= evidence && int64_t(s.lost_frames) * 100 >= int64_t(total) * 2;
      const bool severe_loss = total >= evidence && int64_t(s.lost_frames) * 100 >= int64_t(total) * 8;
      const bool blackout = total >= evidence && int64_t(s.lost_frames) * 100 >= int64_t(total) * 90;
      severe_ = severe_loss ? std::min(2u, severe_ + 1) : 0;
      // Consecutive severe intervals with at least 30% actual frame loss in
      // the current interval are actionable even during startup.
      const bool sustained_heavy_loss = severe_ >= 2 && int64_t(s.lost_frames) * 10 >= int64_t(total) * 3;
      if (!blackout && !sustained_heavy_loss && (now_ms - start_ < 4000 || now_ms < warm_until_)) return current_;
      const bool inflated = base_rtt_ > 0 && s.rtt_ms > base_rtt_ + std::max(15, base_rtt_ / 2);
      const bool slow_decode = s.decode_us > 1000000 / fps_ + 2000;
      const int min_fps = std::min(15, fps_);
      const bool cadence_exhausted = fps_limit == min_fps || (fps_limit == 0 && fps_ <= min_fps);
      const bool narrow_overload = cadence_exhausted && current_ <= floor_ && current_ > EmergencyFloorKbps &&
        severe_loss && !slow_decode && (current_ < floor_ || int64_t(s.lost_frames) * 5 >= total) &&
        (!changed_ || now_ms - last_change_ >= 2000);
      narrow_loss_ = narrow_overload ? std::min(2u, narrow_loss_ + 1) : 0;
      const bool emergency_cut = narrow_loss_ == 2;
      // Moonlight's warning covers a longer window and may remain latched after
      // the loss has ended. It cannot override fresh loss-free frame counts or
      // turn an RTT-only reduction into a cut below the RTT quality safeguard.
      const bool warned_loss = !quality_guard_ && s.poor && s.lost_frames > 0 && !slow_decode;
      // A slow decoder, high geographical RTT or a single jitter spike is not congestion.
      const bool bad = loss || warned_loss || inflated;
      if (bad) {
        good_ = probe_good_ = 0; ++bad_;
        // An upward probe has not earned its extra bandwidth yet. A confirmed
        // failure rolls it back immediately instead of waiting for the ordinary
        // cut interval, and repeated failures space further attempts apart.
        const bool failed_probe = probing_ && (severe_loss || bad_ >= 2);
        const auto cut_interval = emergency_cut ? 2000u : blackout ? 1000u : sustained_heavy_loss ? 2000u : 4000u;
        if ((severe_loss || bad_ >= 2) && (failed_probe || !changed_ || now_ms - last_change_ >= cut_interval)) {
          // RTT alone is deliberately limited: a different route can have a higher base RTT.
          // Loss alone is not a capacity estimate. A latched warning and small
          // recurring Wi-Fi losses used to ratchet a healthy 28 Mbps stream to
          // 2 Mbps. Below 65% require rising RTT with actual losses, two severe
          // loss intervals, or the already corroborated near-total blackout.
          const bool deep_backoff = (loss || warned_loss) &&
            (!quality_guard_ || inflated || severe_ >= 2 || blackout);
          const int minimum = emergency_cut ? EmergencyFloorKbps : deep_backoff ? floor_ : std::max(floor_, ceiling_ * 65 / 100);
          const int factor = emergency_cut ? 70 : blackout ? 50 : severe_loss ? 70 : 80;
          int next = std::max(minimum, current_ * factor / 100);
          if (failed_probe) {
            next = std::min(next, safe_);
            probing_ = false; confirmed_probes_ = 0;
            failures_ = std::min(3u, failures_ + 1);
            hold_until_ = now_ms + (15000ull << (failures_ - 1));
          }
          if (next < current_) change(next, now_ms);
          bad_ = 0;
        }
      } else {
        bad_ = 0;
        // Count wall-clock healthy time, not request count. Missing feedback is not health.
        if (slow_decode || !allow_recovery) cancel_probe(now_ms);
        if (slow_decode) { good_ = 0; return current_; }
        good_ = std::min<uint64_t>(60000, good_ + std::min<uint64_t>(elapsed, 2500));
        if (probing_) {
          // Three seconds of fresh, loss-free feedback confirm this step.
          // A lone jitter/loss sample cannot confirm or immediately cut it.
          probe_good_ = !quality_guard_ && s.lost_frames > 0 ? 0 : probe_good_ + std::min<uint64_t>(elapsed, 2500);
          if (probe_good_ < 3000) {
            if (now_ms - last_change_ >= 10000) cancel_probe(now_ms);
            return current_;
          }
          probing_ = false;
          confirmed_probes_ = std::min(2u, confirmed_probes_ + 1);
          if (confirmed_probes_ >= 2) failures_ = 0;
          if (current_ == ceiling_) { failures_ = confirmed_probes_ = 0; return current_; }
          if (fps_limit) return current_;  // Leave the next upward step available to cadence.
        }
        const bool narrow = current_ < floor_;
        if (allow_recovery && good_ >= (narrow ? 8000u : 15000u) && now_ms >= hold_until_ &&
            (!changed_ || now_ms - last_change_ >= 3000) && current_ < ceiling_) {
          // Bound each probe to 20% of the current rate and 10% of the user's
          // ceiling (with a 500 kbps minimum). Use a smaller 10% step after
          // failure or while recovering from a deeply reduced budget.
          const int divisor = failures_ || current_ <= ceiling_ / 2 ? 10 : 5;
          const int step = narrow ? std::clamp(current_ / 10, 100, 200) :
            std::min(std::max(500, ceiling_ / 10), std::max(500, current_ / divisor));
          safe_ = current_; probing_ = true; probe_good_ = 0;
          change(std::min(ceiling_, current_ + step), now_ms);
        }
      }
      return current_;
    }

    stream_target_t feedback(sample_t sample, uint64_t now_ms, bool rate_unresponsive) {
      const bool was_at_floor = current_ <= floor_;
      const bool was_at_minimum_budget = current_ <= EmergencyFloorKbps;
      const int fps_limit = cadence_.limit();
      const int previous_budget = current_;
      const bool bitrate_turn = probing_ || cadence_.can_probe_bitrate(now_ms);
      const int budget = update(sample, now_ms, bitrate_turn, fps_limit);
      cadence_.update(sample.received_frames, sample.lost_frames, was_at_floor && budget <= floor_, now_ms,
        rate_unresponsive, was_at_minimum_budget && budget <= EmergencyFloorKbps,
        !probing_ && budget >= previous_budget);
      return {budget, cadence_.limit()};
    }

    int current() const { return current_; }
    int ceiling() const { return ceiling_; }
    int floor() const { return floor_; }

  private:
    static constexpr int EmergencyFloorKbps = 1000;
    void cancel_probe(uint64_t now) {
      if (!probing_) return;
      change(safe_, now); probing_ = false; probe_good_ = 0; good_ = 0;
      confirmed_probes_ = 0; hold_until_ = now + 15000;
    }
    void observe_rtt(int rtt, uint64_t now, bool stale) {
      const uint64_t bucket = now / 5000;
      if (!rtt_started_ || stale || bucket - rtt_bucket_ >= rtt_window_.size()) rtt_window_.fill(0);
      else for (auto tick = rtt_bucket_ + 1; tick <= bucket; ++tick) rtt_window_[tick % rtt_window_.size()] = 0;
      rtt_started_ = true; rtt_bucket_ = bucket;
      auto &minimum = rtt_window_[bucket % rtt_window_.size()];
      if (rtt > 0 && (!minimum || rtt < minimum)) minimum = rtt;
      base_rtt_ = 0;
      for (const int value : rtt_window_) if (value > 0 && (!base_rtt_ || value < base_rtt_)) base_rtt_ = value;
    }
    void change(int next, uint64_t now) { current_ = next; narrow_loss_ = 0; last_change_ = now; changed_ = true; }
    int ceiling_, floor_, current_, fps_, base_rtt_ = 0, safe_ = 0;
    int pending_received_ = 0, pending_lost_ = 0;
    std::array<int, 12> rtt_window_ {};
    uint64_t rtt_bucket_ = 0;
    bool rtt_started_ = false;
    unsigned bad_ = 0, severe_ = 0, narrow_loss_ = 0, failures_ = 0, confirmed_probes_ = 0;
    uint64_t start_ = 0, last_sample_ = 0, last_change_ = 0, warm_until_ = 0, good_ = 0;
    bool started_ = false, changed_ = false;
    uint64_t probe_good_ = 0, hold_until_ = 0;
    bool probing_ = false;
    bool quality_guard_ = false;
    cadence_controller_t cadence_;
  };

#ifdef BEAM_RUST_NETWORK
  class rust_controller_t {
  public:
    explicit rust_controller_t(int ceiling_kbps, int fps, bool quality_guard = false, int initial_kbps = 0) :
        ceiling_(normalize_ceiling(ceiling_kbps)),
        floor_(std::min(ceiling_, 2000)),
        current_(normalize_initial(ceiling_, initial_kbps)),
        controller_(beam_net_controller_new_with_start(ceiling_, fps, quality_guard, current_), beam_net_controller_free) {}

    int update(sample_t sample, uint64_t now_ms, bool allow_recovery = true) {
      current_ = beam_net_controller_update(controller_.get(),
        {sample.rtt_ms, sample.received_frames, sample.lost_frames, sample.decode_us, sample.poor},
        now_ms, allow_recovery);
      return current_;
    }

    stream_target_t feedback(sample_t sample, uint64_t now_ms, bool rate_unresponsive) {
      const auto target = beam_net_controller_feedback(controller_.get(),
        {sample.rtt_ms, sample.received_frames, sample.lost_frames, sample.decode_us, sample.poor},
        now_ms, rate_unresponsive);
      current_ = target.budget_kbps;
      return {target.budget_kbps, target.limit_fps};
    }

    int observe_path(sample_t sample, int fec_ceiling, uint64_t now_ms) {
      return beam_net_controller_observe_path(controller_.get(), sample.spread_ms, sample.packet_loss_permille, fec_ceiling, now_ms);
    }

    int current() const { return current_; }
    int ceiling() const { return ceiling_; }
    int floor() const { return floor_; }

  private:
    int ceiling_, floor_, current_;
    std::unique_ptr<BeamNetController, decltype(&beam_net_controller_free)> controller_;
  };

  using controller_t = rust_controller_t;
#else
  using controller_t = cpp_controller_t;
#endif

  /** Match the existing RTSP budget calculation, including fixed audio and FEC.
   * A bitrate request includes FEC; it is not the raw encoder rate. */
  inline int encoder_kbps(int budget, int fec_percent, int audio_kbps) {
#ifdef BEAM_RUST_NETWORK
    return beam_net_encoder_kbps(budget, fec_percent, audio_kbps);
#else
    int64_t rate = std::max(0, budget);
    if (fec_percent >= 0 && fec_percent <= 80) rate /= 100.f / (100 - fec_percent);
    rate -= std::min<int64_t>(std::max(0, audio_kbps), rate / 5);
    rate -= std::min<int64_t>(500, rate / 10);
    return int(std::max<int64_t>(1, rate));
#endif
  }

  /** HTTP owns policy/mutex; only atomic targets cross into the encoder thread.
   * An encoder failure disables adaptation for this session, not the connection. */
  class state_t {
  public:
    state_t(int ceiling, int fps, int fec, int audio, std::string epoch, bool encoder_guard = true, bool quality_guard = false, int initial_kbps = 0) :
        epoch(std::move(epoch)), encoder_guard_enabled(encoder_guard), quality_guard_enabled(quality_guard), policy_(ceiling, fps, quality_guard, initial_kbps), fec_(fec), audio_(audio),
        nominal_video_kbps_(encoder_kbps(policy_.ceiling(), fec, audio)) {
      budget_kbps.store(policy_.current());
      fec_percent.store(fec);
    }

    bool observing_output() const {
      const int applied = applied_kbps.load(std::memory_order_relaxed);
      return encoder_guard_enabled && backend.load(std::memory_order_acquire) == 1 &&
             target_kbps.load(std::memory_order_relaxed) > 0 && applied > 0 &&
             int64_t(applied) * 10 <= int64_t(nominal_video_kbps_) * 9;
    }

    bool feedback(const sample_t &s, uint64_t now_ms) {
      std::lock_guard lock(mutex_);
      if (backend.load(std::memory_order_acquire) != 1) return false;
      // Some hardware/content combinations keep overshooting after a live
      // bitrate cut. Waiting for the 2 Mbps floor then amplifies IDR congestion.
      const bool overshooting = encoder_guard_enabled &&
        encoded_rate.unresponsive(applied_kbps.load(std::memory_order_relaxed), nominal_video_kbps_, now_ms);
#ifdef BEAM_RUST_NETWORK
      fec_percent.store(policy_.observe_path(s, fec_, now_ms), std::memory_order_relaxed);
#endif
      const auto target = policy_.feedback(s, now_ms, overshooting);
      frame_limit_fps.store(target.limit_fps, std::memory_order_relaxed);
      budget_kbps.store(target.budget_kbps, std::memory_order_relaxed);
      target_kbps.store(encoder_kbps(target.budget_kbps, fec_percent.load(std::memory_order_relaxed), audio_), std::memory_order_relaxed);
      return true;
    }

    const std::string epoch;
    const bool encoder_guard_enabled;
    const bool quality_guard_enabled;
    std::atomic<int> backend {0};  ///< 0: preparing, 1: supports live rate changes, -1: fixed.
    std::atomic<int> target_kbps {0}, applied_kbps {0}, budget_kbps {0};
    std::atomic<int> frame_limit_fps {0};
    std::atomic<int> fec_percent {0};
    std::atomic<uint64_t> stale_video_frames {0};
    encoded_rate_t encoded_rate;

  private:
    std::mutex mutex_;
    controller_t policy_;
    int fec_, audio_, nominal_video_kbps_;
  };
}

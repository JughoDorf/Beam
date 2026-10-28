// Pure-clock scheduling for the loopback measurement fixture, never production media traffic.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace beam::measurement {
  /** Deterministic 100 -> 40 -> 100 Mbit/s service. An optional outage pauses
   * serialization itself, so the queued packets cannot all finish at outage end.
   * All times are seconds relative to the first video packet. */
  class capacity_schedule_t {
  public:
    static constexpr double low_start = 20.0, recovery = 50.0;
    static constexpr double outage_start = 30.0, outage_end = 30.120;
    static constexpr double queue_limit = 0.050;
    struct admission_t { bool accepted; double finish, queued_seconds; };

    explicit capacity_schedule_t(bool outage = false) : outage_(outage) {}

    double capacity(double at) const {
      if (outage_ && at >= outage_start && at < outage_end) return 0;
      return at < low_start || at >= recovery ? 100e6 : 40e6;
    }

    /** Finish a packet's bit service across rate transitions and outage boundaries. */
    double service_finish(double at, std::size_t bytes) const {
      double bits = double(bytes) * 8;
      while (bits > 0) {
        if (outage_ && at >= outage_start && at < outage_end) { at = outage_end; continue; }
        const double rate = capacity(at);
        double boundary = std::numeric_limits<double>::infinity();
        if (at < low_start) boundary = low_start;
        else if (outage_ && at < outage_start) boundary = outage_start;
        else if (at < recovery) boundary = recovery;
        const double available = (boundary - at) * rate;
        if (bits <= available) return at + bits / rate;
        bits -= available;
        at = boundary;
      }
      return at;
    }

    /** Tail-drop if completion would exceed 50 ms, including serialization and
     * any known outage. Rejection never consumes future link capacity. */
    admission_t offer(double arrival, std::size_t bytes) {
      if (!std::isfinite(arrival) || arrival < 0 || !bytes || bytes > 65536) return {false, 0, 0};
      const double finish = service_finish((std::max)(arrival, next_free_), bytes);
      const double queued = finish - arrival;
      if (queued > queue_limit) return {false, finish, queued};
      next_free_ = finish;
      return {true, finish, queued};
    }

  private:
    bool outage_;
    double next_free_ = 0;
  };
}

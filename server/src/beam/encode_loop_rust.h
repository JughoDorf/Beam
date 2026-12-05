#pragma once

#include <cstdint>
#include <limits>

namespace beam::encode_loop {
  constexpr auto no_timestamp = std::numeric_limits<std::int64_t>::min();

  struct Options {
    double minimum_fps;
    std::int32_t rate_millihertz;
    bool input_only;
  };

  struct State {
    std::int32_t limit_fps;
    std::uint8_t phase;
    bool shutdown, running, narrow_recovery;
  };

  struct Counters {
    std::uint64_t captured, encoded, timing_filtered, network_filtered;
  };

  struct Operations {
    std::int64_t (*now)(void *) noexcept;
    bool (*load_dummy)(void *) noexcept;
    void (*state)(void *, State *) noexcept;
    std::int32_t (*recovery)(void *) noexcept;
    bool (*image_ready)(void *) noexcept;
    std::int32_t (*read_image)(void *, std::int64_t, std::int64_t *) noexcept;
    bool (*finish_image)(void *, bool) noexcept;
    bool (*encode)(void *, std::int32_t, std::int64_t) noexcept;
    void (*submitted_idr)(void *) noexcept;
    void (*request_normal)(void *) noexcept;
    void (*report)(void *, const Counters *, double, std::int32_t) noexcept;
  };

  extern "C" bool beam_encode_loop_run(void *, const Operations *, const Options *, std::int32_t *);
}

#pragma once

#include <cstdint>

namespace beam::capture_worker {
  enum class Exit : std::uint8_t { stopped, lease_timeout, open_timeout };

  struct Callbacks {
    bool (*running)(void *) noexcept;
    bool (*open_initial)(void *) noexcept;
    void (*publish)(void *, std::uint8_t) noexcept;
    bool (*capture_until_reopen)(void *) noexcept;
    void (*clear_frames)(void *) noexcept;
    bool (*drain_leases)(void *) noexcept;
    bool (*select_source)(void *) noexcept;
    bool (*open_source)(void *) noexcept;
  };

  extern "C" std::uint8_t beam_capture_worker_run(void *, const Callbacks *);
}

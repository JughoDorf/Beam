#pragma once

#include <cstddef>
#include <cstdint>

namespace beam::capture_session {
  enum class Display : std::uint8_t { waiting, ready, ended };
  enum class Encode : std::uint8_t { finished, failed, fatal };

  struct Callbacks {
    bool (*stopping)(void *) noexcept;
    bool (*begin)(void *) noexcept;
    void (*interrupt)(void *) noexcept;
    void (*finish)(void *) noexcept;
    void *(*create_source)(void *, const char *, std::size_t) noexcept;
    void (*destroy_source)(void *) noexcept;
    bool (*attach)(void *, void *source) noexcept;
    bool (*active)(void *) noexcept;
    std::uint8_t (*wait_display)(void *, std::uint32_t) noexcept;
    std::uint8_t (*encode)(void *, std::int32_t *) noexcept;
    bool (*source_ready)(void *) noexcept;
  };

  extern "C" void beam_capture_session_run(void *, const Callbacks *, const void *registry, const void *target);
}

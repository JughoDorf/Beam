#pragma once

#include <cstddef>
#include <cstdint>

#include "src/beam/server_info_rust.h"

namespace beam::displays::rust {
  using server_info::Text;

  struct Device {
    Text id;
    Text capture;
    double refresh;
    std::int32_t width;
    std::int32_t height;
    std::int32_t x;
    std::int32_t y;
    bool primary;
  };

  struct Access {
    const void *context;
    std::size_t count;
    Text (*read_allowed_id)(const void *, std::size_t) noexcept;
    bool enabled;
    bool control;
  };

  enum class Mode : std::uint32_t {
    physical,
    for_user,
    by_app,
    by_capture,
    virtual_entry,
  };

  struct Request {
    Mode mode {};
    std::int32_t app {};
    Text capture {};
    Text virtual_source {};
    const Access *access {};
    bool virtual_ready {};
  };

  struct Display {
    Text id;
    Text capture;
    Text name;
    std::int32_t app;
    std::int32_t number;
    std::int32_t width;
    std::int32_t height;
    std::int32_t refresh;
    std::int32_t x;
    std::int32_t y;
    bool primary;
    bool virtual_screen;
  };

  static_assert(sizeof(void *) != 8 || (sizeof(Device) == 64 && sizeof(Access) == 32 &&
                sizeof(Request) == 56 && sizeof(Display) == 80));

  using Visit = bool (*)(void *, const Display *) noexcept;

  extern "C" bool beam_display_catalogue(const Device *, std::size_t, const Request *, void *, Visit);
  extern "C" std::int32_t beam_display_app_id(Text);
  extern "C" bool beam_display_allowed(const Access *, Text, bool virtual_screen);
}  // namespace beam::displays::rust

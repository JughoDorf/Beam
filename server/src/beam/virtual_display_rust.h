#pragma once

#include <cstdint>
#include <cstddef>
#include <guiddef.h>

namespace beam::virtual_display {
  struct Opened {
    std::uintptr_t handle;
    std::uint64_t watchdog_ms;
  };

  struct Operations {
    int (*open)(Opened *) noexcept;
    bool (*ping)(std::uintptr_t) noexcept;
    void (*close)(std::uintptr_t) noexcept;
  };

  struct DisplayLease;
  struct DisplayOperations {
    bool (*add)(void *) noexcept;
    bool (*resolve)(void *) noexcept;
    void (*remove)(const GUID *) noexcept;
  };

  struct DisplayRect {
    std::int32_t x;
    std::int32_t y;
    std::uint32_t width;
    std::uint32_t height;
    bool operator==(const DisplayRect &) const = default;
  };

  extern "C" int beam_vdisplay_status();
  extern "C" int beam_vdisplay_ensure(const Operations *);
  extern "C" bool beam_vdisplay_with_handle(void *, bool (*)(void *, std::uintptr_t) noexcept);
  extern "C" void beam_vdisplay_shutdown();
  extern "C" DisplayLease *beam_vdisplay_create(const GUID *, const DisplayOperations *, void *);
  extern "C" void beam_vdisplay_remove(DisplayLease *);
  extern "C" bool beam_vdisplay_layout(const DisplayRect *, DisplayRect *, const DisplayRect *, std::size_t count, bool isolated);
}

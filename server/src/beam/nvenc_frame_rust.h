#pragma once

#include <cstddef>
#include <cstdint>

namespace beam::nvenc_frame {
  struct mapped_input {
    void *resource;
    std::uint32_t format;
  };

  struct bitstream {
    void *buffer;
    const std::uint8_t *data;
    std::size_t size;
    std::uint64_t index;
    bool idr;
  };

  struct operations {
    bool (*synchronize)(void *) noexcept;
    bool (*map)(void *, mapped_input *) noexcept;
    bool (*submit)(void *, const mapped_input *, std::uint64_t, bool) noexcept;
    bool (*wait)(void *, std::uint64_t) noexcept;
    bool (*lock)(void *, bitstream *) noexcept;
    bool (*copy)(void *, const bitstream *) noexcept;
    void (*unlock)(void *, void *) noexcept;
    void (*unmap)(void *, void *) noexcept;
  };

  extern "C" bool beam_nvenc_run_frame(void *, const operations *, std::uint64_t, bool);
}

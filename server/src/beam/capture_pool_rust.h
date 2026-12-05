#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace beam::capture_pool {
  struct Pool;
  struct Operations {
    void *(*allocate)(void *) noexcept;
    std::uint16_t (*busy)(void *const *, std::size_t) noexcept;
    void (*release)(void *) noexcept;
  };

  extern "C" Pool *beam_capture_pool_create(const Operations *);
  extern "C" void *beam_capture_pool_acquire(Pool *, void *allocator, std::uint64_t now_ms);
  extern "C" void beam_capture_pool_clear(Pool *);
  extern "C" void beam_capture_pool_destroy(Pool *);

  // Rust owns the frame slots and memory policy. The platform holds a
  // shared_ptr anchor in each slot so the encoder can use the same surface.
  template<class Display, class Image>
  struct images {
    using frame = std::shared_ptr<Image>;

    frame acquire(Display &display) {
      const auto now = std::chrono::steady_clock::now().time_since_epoch();
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
      const auto *selected = static_cast<frame *>(beam_capture_pool_acquire(pool_.get(), &display, ms));
      return selected ? *selected : frame {};
    }

    void clear() { beam_capture_pool_clear(pool_.get()); }

  private:
    static constexpr Operations callbacks {
      .allocate = [](void *display) noexcept -> void * {
        try {
          auto new_frame = static_cast<Display *>(display)->alloc_img();
          return new_frame ? new frame {std::move(new_frame)} : nullptr;
        } catch (...) {
          return nullptr;
        }
      },
      .busy = [](void *const *frames, std::size_t count) noexcept {
        std::uint16_t busy = 0;
        for (std::size_t index = 0; index < count; ++index) {
          const auto *slot = static_cast<const frame *>(frames[index]);
          if (slot && slot->use_count() > 1) busy |= 1u << index;
        }
        return busy;
      },
      .release = [](void *slot) noexcept { delete static_cast<frame *>(slot); },
    };

    std::unique_ptr<Pool, decltype(&beam_capture_pool_destroy)> pool_ {
      beam_capture_pool_create(&callbacks), beam_capture_pool_destroy
    };
  };
}

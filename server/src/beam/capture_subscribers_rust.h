#pragma once

#include <cstdint>

namespace beam::capture_subscribers {
  struct Feed;
  struct Operations {
    bool (*running)(void *) noexcept;
    void (*release)(void *) noexcept;
    void (*publish)(void *, const void *) noexcept;
    void (*discard)(void *) noexcept;
    bool (*copy_config)(void *, void *) noexcept;
  };

  extern "C" Feed *beam_capture_subscribers_create(const Operations *);
  extern "C" void beam_capture_subscribers_free(Feed *);
  extern "C" bool beam_capture_subscribers_enqueue(const Feed *, void *, std::int32_t);
  extern "C" bool beam_capture_subscribers_initial(const Feed *, void *config);
  extern "C" std::int32_t beam_capture_subscribers_frame(const Feed *, const void *image);
  extern "C" void beam_capture_subscribers_discard(const Feed *);
  extern "C" bool beam_capture_subscribers_update_config(const Feed *, void *config);
  extern "C" void beam_capture_subscribers_stop(const Feed *);
}

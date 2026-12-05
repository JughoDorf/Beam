#pragma once

#include <cstdint>

namespace beam::avcodec {
  struct codec {
    void *(*allocate_context)(const void *descriptor) noexcept;
    void (*free_context)(void *context) noexcept;
    std::int32_t (*open)(void *context, const void *descriptor, void **options) noexcept;
    void (*free_options)(void *options) noexcept;
    std::int32_t (*send)(void *, const void *) noexcept;
    std::int32_t (*receive)(void *, void *) noexcept;
    void *(*allocate)() noexcept;
    void (*free)(void *) noexcept;
    std::int32_t again, eof, no_memory;
  };

  using configure = bool (*)(void *user, void *context, void **options, bool fallback) noexcept;
  using report = void (*)(void *user, std::int32_t status, bool retry) noexcept;
  struct encode_result {
    std::int32_t send_error, output_error;
  };

  /// Always takes ownership of the packet, even when returning an error.
  using publish = std::int32_t (*)(void *, void *) noexcept;

  extern "C" void *beam_avcodec_encoder_create(const codec *, const void *descriptor, void *user,
    configure setup, report failure, bool allow_fallback);
  extern "C" void *beam_avcodec_encoder_context(const void *);
  extern "C" encode_result beam_avcodec_encoder_encode(void *, const void *frame,
    void *sink, publish callback);
  extern "C" void beam_avcodec_encoder_free(void *);
}

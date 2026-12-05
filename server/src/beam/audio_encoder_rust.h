#pragma once

#include <cstddef>
#include <cstdint>
#include <opus/opus_multistream.h>

struct beam_opus_api {
  decltype(&opus_multistream_encoder_create) create;
  decltype(&opus_multistream_encoder_ctl) configure;
  decltype(&opus_multistream_encode_float) encode;
  decltype(&opus_multistream_encoder_destroy) destroy;
};

struct beam_opus_format {
  std::int32_t rate, channels, streams, coupled, bitrate, frame_samples;
};

extern "C" {
  void *beam_opus_encoder_create(const beam_opus_api *, const beam_opus_format *, const std::uint8_t *mapping, std::int32_t *error);
  std::int32_t beam_opus_encode(void *, const float *, std::size_t, std::uint8_t *, std::int32_t capacity);
  void beam_opus_encoder_free(void *);
  void *beam_pcm_queue_create(std::size_t block_size);
  bool beam_pcm_queue_push(void *, const float *, std::size_t count);
  bool beam_pcm_queue_pop(void *, float *, std::size_t count);
  std::size_t beam_pcm_queue_stop(void *);
  void beam_pcm_queue_free(void *);
}

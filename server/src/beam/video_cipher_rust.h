#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
  void *beam_video_cipher_create(const std::uint8_t *key, std::size_t length);
  void beam_video_cipher_free(void *cipher);
}

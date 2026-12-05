#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
  void *beam_control_cipher_create(const std::uint8_t *key, std::size_t length);
  void beam_control_cipher_free(void *cipher);
  std::size_t beam_control_seal(void *cipher, const char *data, std::size_t length, std::uint8_t *output, std::size_t capacity);
}

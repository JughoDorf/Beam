#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
  using beam_audio_emit_t = void (*)(void *, const char *, std::size_t, const char *, std::size_t);
  void *beam_audio_packets_create(const std::uint8_t *key, std::uint32_t key_id, std::uint32_t packet_duration);
  void beam_audio_packets_free(void *packetizer);
  bool beam_audio_packetize(void *packetizer, const std::uint8_t *data, std::size_t length,
    beam_audio_emit_t emit, void *context);
}

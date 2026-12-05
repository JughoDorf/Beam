#pragma once

#include <cstddef>
#include <cstdint>

struct beam_input_queue;
inline constexpr std::size_t beam_input_max_packet = 40;

extern "C" {
  beam_input_queue *beam_input_queue_create();
  void beam_input_queue_free(beam_input_queue *queue);
  std::int32_t beam_input_queue_push(const beam_input_queue *queue, const std::uint8_t *data, std::size_t length, std::uint32_t permission);
  bool beam_input_queue_pop(const beam_input_queue *queue, std::uint8_t *data, std::size_t size);
  void beam_input_queue_reset_controllers(const beam_input_queue *queue);
  void beam_input_queue_close(const beam_input_queue *queue);
  std::uint32_t beam_input_queue_delay(const beam_input_queue *queue, std::uint64_t *samples, bool *capped);
}

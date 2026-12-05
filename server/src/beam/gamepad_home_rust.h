#pragma once

#include <cstdint>

struct beam_gamepad_home {
  std::uint32_t physical_buttons, flags;
};

enum class beam_gamepad_hold : std::uint32_t {
  keep,
  start,
  cancel,
};

struct beam_gamepad_home_update_t {
  std::uint32_t buttons;
  beam_gamepad_hold hold;
};

extern "C" {
  beam_gamepad_home_update_t beam_gamepad_home_update(beam_gamepad_home &state, std::uint32_t buttons);
  bool beam_gamepad_home_begin(beam_gamepad_home &state, std::uint32_t (&reports)[2]);
  std::uint32_t beam_gamepad_home_end(beam_gamepad_home &state);
}

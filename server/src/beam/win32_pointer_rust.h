#pragma once

#include "win32_input_rust.h"

struct beam_win32_pointer_context;

struct beam_win32_pointer_sample {
  std::int32_t offset_x, offset_y, width, height;
  float x, y, pressure, major, minor;
  std::uint32_t id;
  std::uint16_t rotation;
  std::uint8_t event, tool, buttons, tilt;
};

struct beam_win32_pointer_report {
  std::uint32_t error, repeat;
};

static_assert(sizeof(beam_win32_pointer_sample) == 48);
static_assert(sizeof(beam_win32_pointer_report) == 8);

extern "C" {
  bool beam_win32_pointer_available();
  beam_win32_pointer_context *beam_win32_pointer_create();
  void beam_win32_pointer_free(beam_win32_pointer_context *context);
  beam_win32_pointer_report beam_win32_pointer_update(beam_win32_pointer_context *context,
                                                      const beam_win32_pointer_sample *sample,
                                                      bool pen, beam_win32_desktop *desktop);
  beam_win32_pointer_report beam_win32_pointer_refresh(beam_win32_pointer_context *context,
                                                       bool pen, beam_win32_desktop *desktop);
}

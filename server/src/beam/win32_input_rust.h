#pragma once

#include <cstddef>
#include <cstdint>

struct beam_win32_desktop;

extern "C" {
  beam_win32_desktop *beam_win32_desktop_create();
  void beam_win32_desktop_free(beam_win32_desktop *desktop);
  bool beam_win32_mouse_absolute(float x, float y, std::int32_t offset_x, std::int32_t offset_y,
                                std::int32_t width, std::int32_t height, beam_win32_desktop *desktop);
  bool beam_win32_mouse_relative(std::int32_t dx, std::int32_t dy, beam_win32_desktop *desktop);
  bool beam_win32_mouse_button(std::int32_t button, bool release, beam_win32_desktop *desktop);
  bool beam_win32_mouse_scroll(std::int32_t distance, bool horizontal, beam_win32_desktop *desktop);
  bool beam_win32_key(std::uint16_t vk, bool release, std::uint8_t flags, bool always_scan, beam_win32_desktop *desktop);
  bool beam_win32_text(const std::uint8_t *data, std::size_t length, beam_win32_desktop *desktop);
}

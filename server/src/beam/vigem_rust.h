#pragma once

#include <cstddef>
#include <cstdint>

namespace platf {
  struct gamepad_state_t;
}

struct beam_vigem_bus;

struct beam_vigem_feedback {
  std::uint32_t error, flags;
  std::uint16_t low, high;
  std::uint8_t rgb[3];
};

struct beam_vigem_report {
  std::uint32_t error, refresh_ms;
};

static_assert(sizeof(beam_vigem_feedback) == 16);
static_assert(sizeof(beam_vigem_report) == 8);
inline constexpr auto beam_vigem_rumble = 1u;
inline constexpr auto beam_vigem_rgb = 2u;
inline constexpr auto beam_vigem_no_pad = UINT32_MAX;
using beam_vigem_notify = void (*)(void *cookie, const beam_vigem_feedback *feedback);

extern "C" {
  std::uint32_t beam_vigem_probe();
  beam_vigem_bus *beam_vigem_create();
  void beam_vigem_free(beam_vigem_bus *bus);
  bool beam_vigem_active(const beam_vigem_bus *bus);
  std::uint32_t beam_vigem_kind(const beam_vigem_bus *bus, std::size_t slot);
  std::uint32_t beam_vigem_add(beam_vigem_bus *bus, std::size_t slot, bool ds4, bool rumble,
                               beam_vigem_notify notify, void *cookie, std::uint32_t *warning);
  std::uint32_t beam_vigem_remove(beam_vigem_bus *bus, std::size_t slot);
  beam_vigem_report beam_vigem_update(beam_vigem_bus *bus, std::size_t slot, const platf::gamepad_state_t *state,
                                    bool back_click);
  beam_vigem_report beam_vigem_refresh(beam_vigem_bus *bus, std::size_t slot);
  beam_vigem_report beam_vigem_touch(beam_vigem_bus *bus, std::size_t slot, std::uint8_t event, std::uint32_t id, float x, float y);
  beam_vigem_report beam_vigem_motion(beam_vigem_bus *bus, std::size_t slot, std::uint8_t type, float x, float y, float z);
  beam_vigem_report beam_vigem_battery(beam_vigem_bus *bus, std::size_t slot, std::uint8_t state, std::uint8_t percentage);
}

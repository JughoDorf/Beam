#pragma once

#include <cstddef>
#include <cstdint>

struct beam_encoder_modes {
  std::int32_t hevc;
  std::int32_t av1;
};

struct beam_encoder_probe_result {
  beam_encoder_modes modes;
  bool available;
};

struct beam_encoder_selection {
  std::size_t index;
  beam_encoder_modes modes;
};

extern "C" {
  beam_encoder_selection beam_encoder_select(
    std::size_t count, std::size_t configured, std::size_t previous, beam_encoder_modes requested,
    void *context, beam_encoder_probe_result (*probe)(void *, std::size_t, bool) noexcept);
  bool beam_encoder_reuse_probe(
    bool boot_settled, bool displays_known, bool graphics_changed, bool environment_matches,
    bool always_reprobe, bool configured_selected);
}

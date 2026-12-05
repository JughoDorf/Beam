#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
  using beam_config_emit = bool (*)(void *, const std::uint8_t *, std::size_t, const std::uint8_t *, std::size_t) noexcept;
  bool beam_config_visit(const std::uint8_t *, std::size_t, bool first_only, beam_config_emit, void *);
}

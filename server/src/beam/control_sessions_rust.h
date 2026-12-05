#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" {
  struct beam_control_hub;

  struct beam_control_address {
    const char *data;
    std::size_t size;
  };

  enum class beam_control_phase : std::uint8_t { open, stopping, graceful, shutdown };
  struct beam_control_callbacks {
    bool (*stopping)(void *) noexcept;
    bool (*app_running)(void *) noexcept;
    void (*pump)(void *) noexcept;
    void (*timed_out)(void *, std::uintptr_t) noexcept;
    beam_control_phase (*phase)(std::uintptr_t) noexcept;
    void (*pending)(void *, std::uintptr_t) noexcept;
    void (*finish)(void *, std::uintptr_t, beam_control_phase) noexcept;
  };

  beam_control_hub *beam_control_hub_create();
  void beam_control_hub_free(beam_control_hub *);
  bool beam_control_hub_register(beam_control_hub *, std::uintptr_t, bool, std::uint32_t,
    beam_control_address, std::uint64_t, void (*)(std::uintptr_t) noexcept);
  std::uintptr_t beam_control_hub_touch(const beam_control_hub *, std::uintptr_t);
  std::uintptr_t beam_control_hub_claim(beam_control_hub *, std::uintptr_t, std::uint32_t, beam_control_address,
    bool (*)(std::uintptr_t, std::uintptr_t) noexcept);
  void beam_control_hub_run(beam_control_hub *, void *, const beam_control_callbacks *);
}

inline beam_control_address control_address(std::string_view address) {
  return {address.data(), address.size()};
}

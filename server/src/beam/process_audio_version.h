/** @file Process loopback is also implemented by updated Windows 10 2004+. */
#pragma once
#include <cstdint>
namespace beam::process_audio_version {
  // Microsoft's sample lists 20348, while OBS enables the same API at 19041:
  // https://github.com/obsproject/obs-studio/blob/master/plugins/win-wasapi/plugin-main.cpp
  // This is an eligibility check. Activation still verifies the installed API at runtime.
  constexpr bool eligible(std::uint32_t major, std::uint32_t build) {
    return major >= 10 && build >= 19041;
  }
}

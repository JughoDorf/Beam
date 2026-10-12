/**
 * @file src/beam/encoder_warmup.h
 * @brief When to repeat the encoder probe before the first session instead of during it.
 *
 * Sunshine probes encoders at startup and, on Windows, once more when the first session
 * starts, in case the startup probe ran while drivers were still initializing at boot.
 * That second probe costs seconds of the first connection (1.5-5.5 s with Intel Quick Sync
 * on a test laptop). Beam runs the same probe a little earlier, while no client is connecting
 * and only once the system is past its boot phase, so the first session finds it done.
 * video::probe_encoders_ahead() keeps the advertised codecs if that probe fails.
 */
#pragma once

#include <algorithm>
#include <chrono>

namespace beam::encoder_warmup {
  /// System uptime after which boot-time driver initialization is considered finished.
  constexpr std::chrono::milliseconds boot_settled {std::chrono::minutes(2)};
  /// Keep the server's own startup (HTTP, discovery, tray) free of an extra probe.
  constexpr std::chrono::milliseconds after_start {std::chrono::seconds(15)};

  /**
   * @brief Time to wait before the early probe.
   * @param uptime System uptime now.
   * @param since_start Time since the server started.
   * @return Zero or a positive delay.
   */
  inline std::chrono::milliseconds delay(std::chrono::milliseconds uptime, std::chrono::milliseconds since_start) {
    return std::max({boot_settled - uptime, after_start - since_start, std::chrono::milliseconds::zero()});
  }

  /**
   * @brief Whether the early probe may run now.
   *
   * Once any client asked to launch, the launch path probes as before; an active
   * stream must never share the display and encoder with a probe.
   *
   * @param launch_requested A launch or resume request has been received.
   * @param sessions Active streaming sessions.
   */
  inline bool allowed(bool launch_requested, int sessions) {
    return !launch_requested && sessions == 0;
  }
}  // namespace beam::encoder_warmup

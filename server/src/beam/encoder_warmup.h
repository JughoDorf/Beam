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
#include <mutex>
#include <utility>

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

  /**
   * @brief Serialize the early probe with the beginning of a launch or resume.
   *
   * A launch must claim this gate before changing display or encoder state. If a
   * probe is already running, it finishes first. Once a launch has claimed the
   * gate, no early probe may start, even if there are not yet active RTSP sessions.
   * The idle check and the complete probe share the same lock; a separate atomic
   * check before acquiring the encoder-probe lock would leave a launch race.
   */
  class gate_t {
  public:
    /// Call at the start of both launch and resume, before display preparation.
    void begin_launch() {
      std::lock_guard lock {mutex_};
      launch_requested_ = true;
    }

    /**
     * @brief Run the probe under the gate only if no launch or session exists.
     * @param session_count Callable returning the current active session count.
     * @param probe Callable running the entire early encoder probe.
     * @return True if the probe ran, false if it was skipped.
     */
    template<class SessionCount, class Probe>
    bool probe_if_idle(SessionCount &&session_count, Probe &&probe) {
      std::lock_guard lock {mutex_};
      if (launch_requested_ || std::forward<SessionCount>(session_count)() != 0) {
        return false;
      }
      std::forward<Probe>(probe)();
      return true;
    }

  private:
    std::mutex mutex_;
    bool launch_requested_ {false};
  };
}  // namespace beam::encoder_warmup

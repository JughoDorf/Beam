/**
 * @file src/beam/display_switch.h
 * @brief Screen switch state shared by the HTTP handlers and the capture thread.
 */
#pragma once

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace beam::screens {
  /**
   * @brief The screen a client asked for, the one being opened and the one captured now.
   * @details Not thread-safe: the caller holds its own mutex. A request is compared with the
   *          screen the capture is moving to, so a quick A -> B -> A is not lost while B opens.
   */
  class switch_state_t {
  public:
    using clock = std::chrono::steady_clock;

    /** @brief Client choice (empty: capture follows the stream's own screen). @return true to wake the capture. */
    bool request(const std::string &name, clock::time_point now = clock::now()) {
      requested = name;
      requested_at.reset();
      const auto &target = opening.empty() ? active : opening;
      // Without an active capture the new stream simply starts on the requested screen.
      if (name.empty() || active.empty() || target == name) return false;
      requested_at = now;
      return true;
    }

    /** @brief A hotkey replaces the pending HTTP choice and must not inherit its timestamp. */
    void request_hotkey() {
      requested_at.reset();
    }

    /** @brief The capture resolved a switch and opens @p name; a hotkey choice replaces the client's. */
    void begin(const std::string &name, bool hotkey) {
      opening = name;
      if (hotkey) requested = name;
      // All requests coalesced into this selection have now been handled. A request
      // arriving after begin() receives its own timestamp for the following switch.
      requested_at.reset();
    }

    /** @brief The capture now shows @p name (empty: capture stopped). */
    void finish(const std::string &name) {
      active = name;
      opening.clear();
      if (active.empty()) requested_at.reset();
    }

    /** @brief After finish(): another choice has no event yet (empty list: not enumerated at startup). */
    bool followup(const std::vector<std::string> &available, bool pending_switch) const {
      return !pending_switch && !requested.empty() && !active.empty() && requested != active &&
             (available.empty() || std::find(available.begin(), available.end(), requested) != available.end());
    }

    /** @brief When the pending client request was made, consumed by the capture's timing. */
    std::optional<clock::time_point> take_request_time() {
      auto result = requested_at;
      requested_at.reset();
      return result;
    }

    std::string requested;  ///< Screen the Beam client asked for (capture name).
    std::string opening;  ///< Screen being opened by a switch, empty otherwise.
    std::string active;  ///< Screen captured now, empty while capture is idle.

  private:
    std::optional<clock::time_point> requested_at;
  };

  /** @brief Phase times of one switch; logged when the new screen delivers its first frame. */
  struct switch_timing_t {
    using clock = std::chrono::steady_clock;
    clock::time_point requested;  ///< HTTP request, or the moment the capture noticed a hotkey.
    clock::time_point noticed;  ///< Capture saw the switch event.
    clock::time_point released;  ///< All encoders released the previous screen.
    clock::time_point enumerated;  ///< Screen list refreshed and target resolved.
    clock::time_point opened;  ///< New screen opened for capture.

    std::string summary(const std::string &name, clock::time_point first_frame) const {
      const auto ms = [](clock::time_point from, clock::time_point to) {
        return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count());
      };
      return "Beam: display switch to [" + name + "]: wait " + ms(requested, noticed) + " ms, release " +
             ms(noticed, released) + " ms, enumerate " + ms(released, enumerated) + " ms, open " +
             ms(enumerated, opened) + " ms, first frame " + ms(opened, first_frame) + " ms, total " +
             ms(requested, first_frame) + " ms";
    }
  };
}  // namespace beam::screens

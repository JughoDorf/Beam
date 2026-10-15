/** @file Explicit endpoint routing policy. No mixing, attenuation or OS setting changes. */
#pragma once
#include "audio_exclusion.h"

namespace beam::audio_route {
  enum class status { ready, wrong_device, application_on_capture, unavailable };

  inline bool valid_device(std::string_view id) {
    return id.size() >= 16 && id.size() <= 256 && id.starts_with("{0.0.0.") &&
      id.find_first_of("/\\\r\n\t:;=\"<>|*?#") == std::string_view::npos &&
      std::all_of(id.begin(), id.end(), [](unsigned char c) { return c >= 32 && c != 127; });
  }

  inline status classify(const std::vector<audio_exclusion::process> &processes,
      std::string_view app, const std::vector<std::uint32_t> &capture_sessions) {
    const auto roots = audio_exclusion::roots(processes, app);
    for (const auto &root : roots) {
      if (!root.created) return status::unavailable;
      for (auto pid : capture_sessions)
        if (audio_exclusion::in_tree(processes, root, pid)) return status::application_on_capture;
    }
    return status::ready;
  }
}

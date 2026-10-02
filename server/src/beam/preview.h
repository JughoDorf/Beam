/**
 * @file src/beam/preview.h
 * @brief Small, rate-limited desktop previews for authenticated Beam clients.
 */
#pragma once
#include <cstdint>
#include <vector>
#include "src/beam/displays.h"

namespace beam::preview {
  /**
   * @brief Return a cached JPEG, capturing at most once every 15 seconds per display.
   * @details New captures are suppressed while a stream is active. The caller must
   *          validate the client's permission for the selected physical display.
   * @param display Authorized physical display to preview.
   * @param capture_allowed Whether the host is idle and may capture a new preview.
   * @return JPEG bytes, or an empty vector if no preview is available.
   */
  std::vector<std::uint8_t> get(const displays::display_t &display, bool capture_allowed);
}

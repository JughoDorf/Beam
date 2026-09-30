/**
 * @file src/beam/displays.h
 * @brief Declarations for the Beam view of the host's displays.
 *
 * Beam clients see the host's screens instead of applications: every active
 * monitor, numbered left to right, and a virtual screen that Apollo creates for
 * the stream at the client's resolution and refresh rate.
 */
#pragma once

// standard includes
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// local includes
#include "src/beam/users.h"

namespace beam::displays {
  /**
   * @brief Capture selector and ID of the virtual screen entry.
   */
  constexpr std::string_view VIRTUAL_ID = "beam:virtual";

  /**
   * @brief One screen as the client sees it.
   */
  struct display_t {
    std::string id;  ///< Stable device ID from display enumeration.
    std::string capture_name;  ///< Capture selector, e.g. `\\.\DISPLAY1` on Windows.
    std::string name;  ///< Human-readable name shown to the user.
    int number = 0;  ///< 1-based position, left to right, top to bottom.
    int width = 0;  ///< Width in pixels.
    int height = 0;  ///< Height in pixels.
    int refresh = 0;  ///< Refresh rate in Hz, rounded.
    bool primary = false;  ///< Whether this is the primary display.
    int app_id = 0;  ///< App ID the client uses to launch this display.
    int x = 0;  ///< Left edge in desktop coordinates.
    int y = 0;  ///< Top edge in desktop coordinates.
    bool is_virtual = false;  ///< The virtual screen, created for the stream.
  };

  /**
   * @brief Whether the user may stream this display.
   * @details The virtual screen becomes the primary display of the host for the stream:
   *          only for users with control.
   *
   * @param user The user.
   * @param display The display.
   * @return `true` when allowed.
   */
  bool allowed(const users::user_t &user, const display_t &display);

  /**
   * @brief The active monitors, numbered by position (not the virtual screen of a stream).
   *
   * @return Displays sorted left to right, top to bottom.
   */
  std::vector<display_t> list();

  /**
   * @brief What a user may stream: the allowed monitors and, with control, the virtual screen.
   *
   * @param user The user.
   * @return Displays for the client's list.
   */
  std::vector<display_t> list_for(const users::user_t &user);

  /**
   * @brief The virtual screen entry.
   */
  display_t virtual_entry();

  /**
   * @brief Find a display by the app ID the client launches.
   *
   * @param app_id App ID from the list.
   * @return The display, if it exists now.
   */
  std::optional<display_t> find_app(int app_id);

  /**
   * @brief Find a display by its capture selector.
   *
   * @param capture_name Capture selector.
   * @return The display, if it exists now.
   */
  std::optional<display_t> find_capture(std::string_view capture_name);

  /**
   * @brief Stable app ID of a display: a hash of its device ID.
   *
   * @param device_id Device ID.
   * @return Positive app ID.
   */
  int app_id_of(std::string_view device_id);
}  // namespace beam::displays

/**
 * @file src/beam/displays.cpp
 * @brief Definitions for the Beam view of the host's displays.
 */
// standard includes
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <set>

#ifdef _WIN32
  // platform includes
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#endif

// local includes
#include "src/beam/displays.h"
#include "src/display_device.h"
#include "src/platform/common.h"
#include "src/process.h"
#ifdef _WIN32
  #include "src/platform/windows/virtual_display.h"
#endif

namespace beam::displays {
  std::vector<display_t> list() {
    struct entry_t {
      display_t display;
      int x = 0;
      int y = 0;
    };



    std::vector<entry_t> entries;
    for (const auto &device : display_device::enumerate_devices()) {
      // Only active displays can be captured.
      if (!device.m_info || device.m_display_name.empty()) {
        continue;
      }
      // The virtual screen Beam created for the stream has its own entry
      if (proc::proc.virtual_display && device.m_display_name == proc::proc.display_name) {
        continue;
      }

      entry_t entry;
      auto &display = entry.display;
      display.id = device.m_device_id;
      display.capture_name = device.m_display_name;
      display.name = "Экран";
      display.width = static_cast<int>(device.m_info->m_resolution.m_width);
      display.height = static_cast<int>(device.m_info->m_resolution.m_height);
      display.primary = device.m_info->m_primary;
      display.app_id = app_id_of(display.id);

      const auto &rate = device.m_info->m_refresh_rate;
      if (const auto *fp = std::get_if<double>(&rate)) {
        display.refresh = static_cast<int>(std::lround(*fp));
      } else if (const auto *rational = std::get_if<display_device::Rational>(&rate); rational && rational->m_denominator) {
        display.refresh = static_cast<int>(std::lround(static_cast<double>(rational->m_numerator) / rational->m_denominator));
      }

      entry.x = device.m_info->m_origin_point.m_x;
      entry.y = device.m_info->m_origin_point.m_y;
      display.x = entry.x;
      display.y = entry.y;
      entries.push_back(std::move(entry));
    }

    std::ranges::sort(entries, [](const entry_t &a, const entry_t &b) {
      return a.x != b.x ? a.x < b.x : a.y < b.y;
    });

    std::vector<display_t> result;
    result.reserve(entries.size());
    for (auto &entry : entries) {
      entry.display.number = static_cast<int>(result.size()) + 1;
      {
        entry.display.name = "Экран " + std::to_string(entry.display.number);
      }
      result.push_back(std::move(entry.display));
    }
    return result;
  }

  display_t virtual_entry() {
    display_t entry;
    entry.id = VIRTUAL_ID;
    entry.capture_name = VIRTUAL_ID;
    entry.name = "Виртуальный экран";
    entry.app_id = app_id_of(entry.id);
    // Beam creates it at the resolution and refresh rate the client asks for
    entry.is_virtual = true;
    return entry;
  }

  namespace {
    /**
     * @brief Whether the virtual screen driver (SudoVDA) is working.
     */
    bool virtual_available() {
#ifdef _WIN32
      return proc::vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK;
#else
      return false;
#endif
    }
  }  // namespace

  bool allowed(const users::user_t &user, const display_t &display) {
    if (!user.enabled) {
      return false;
    }
    if (display.is_virtual) {
      // Created for a stream, it becomes the primary display of the host: only for users
      // who may control it
      return user.control;
    }
    return users::display_allowed(user, display.id);
  }

  std::vector<display_t> list_for(const users::user_t &user) {
    const auto displays = list();
    std::vector<display_t> result;
    for (const auto &display : displays) {
      if (allowed(user, display)) {
        result.push_back(display);
      }
    }
    if (user.control && virtual_available()) {
      result.push_back(virtual_entry());
    }
    return result;
  }

  std::optional<display_t> find_app(int app_id) {
    auto displays = list();
    for (auto &display : displays) {
      if (display.app_id == app_id) {
        return display;
      }
    }
    if (app_id == app_id_of(VIRTUAL_ID)) {
      return virtual_entry();
    }
    return std::nullopt;
  }

  std::optional<display_t> find_capture(std::string_view capture_name) {
    if (proc::proc.virtual_display && (capture_name.empty() || capture_name == VIRTUAL_ID || capture_name == proc::proc.display_name)) {
      for (const auto &device : display_device::enumerate_devices()) {
        if (!device.m_info || device.m_display_name != proc::proc.display_name) continue;
        auto display = virtual_entry();
        display.capture_name = device.m_display_name;
        display.width = static_cast<int>(device.m_info->m_resolution.m_width);
        display.height = static_cast<int>(device.m_info->m_resolution.m_height);
        display.x = device.m_info->m_origin_point.m_x;
        display.y = device.m_info->m_origin_point.m_y;
        return display;
      }
    }
    auto displays = list();
    for (auto &display : displays) {
      if (display.capture_name == capture_name) {
        return display;
      }
    }
    if (capture_name == VIRTUAL_ID) {
      return virtual_entry();
    }
    return std::nullopt;
  }

  int app_id_of(std::string_view device_id) {
    // FNV-1a, folded to a positive 31-bit value.
    std::uint32_t hash = 2166136261u;
    for (const unsigned char c : device_id) {
      hash ^= c;
      hash *= 16777619u;
    }
    const auto id = static_cast<int>(hash & 0x7FFFFFFF);
    return id ? id : 1;
  }
}  // namespace beam::displays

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
  namespace {
#ifdef _WIN32
    /**
     * @brief GDI names (e.g. `\\.\DISPLAY1`) of the panels built into the computer.
     *
     * @return Names of active displays connected internally, like a laptop screen.
     */
    std::set<std::string> internal_outputs() {
      std::set<std::string> result;

      UINT32 path_count = 0;
      UINT32 mode_count = 0;
      if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) {
        return result;
      }
      std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
      std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
      if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) != ERROR_SUCCESS) {
        return result;
      }

      for (UINT32 x = 0; x < path_count; ++x) {
        const auto technology = paths[x].targetInfo.outputTechnology;
        if (technology != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL &&
            technology != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED &&
            technology != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED) {
          continue;
        }

        DISPLAYCONFIG_SOURCE_DEVICE_NAME source {};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[x].sourceInfo.adapterId;
        source.header.id = paths[x].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) {
          continue;
        }

        // GDI device names are plain ASCII
        std::string name;
        for (const wchar_t *c = source.viewGdiDeviceName; *c; ++c) {
          name.push_back(static_cast<char>(*c));
        }
        result.insert(std::move(name));
      }
      return result;
    }
#else
    std::set<std::string> internal_outputs() {
      return {};
    }
#endif

    /**
     * @brief What the user calls the monitor: its model, or a description when it has none.
     *
     * @param device Enumerated display.
     * @param internal Whether the display is built into the computer.
     * @return Model name, or empty when nothing is known.
     */
    std::string model_of(const display_device::EnumeratedDevice &device, bool internal) {
      if (!device.m_friendly_name.empty()) {
        return device.m_friendly_name;
      }
      if (internal) {
        return "Встроенный экран";
      }
      if (device.m_edid && !device.m_edid->m_manufacturer_id.empty()) {
        return "Монитор " + device.m_edid->m_manufacturer_id + " " + device.m_edid->m_product_code;
      }
      return {};
    }
  }  // namespace

  std::vector<display_t> list() {
    struct entry_t {
      display_t display;
      int x = 0;
      int y = 0;
    };

    const auto internal = internal_outputs();

    std::vector<entry_t> entries;
    for (const auto &device : display_device::enumerate_devices()) {
      // Only active displays can be captured.
      if (!device.m_info || device.m_display_name.empty()) {
        continue;
      }
      // The virtual screen Apollo created for the stream has its own entry
      if (proc::proc.virtual_display && device.m_display_name == proc::proc.display_name) {
        continue;
      }

      entry_t entry;
      auto &display = entry.display;
      display.id = device.m_device_id;
      display.capture_name = device.m_display_name;
      display.name = model_of(device, internal.contains(device.m_display_name));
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
      if (entry.display.name.empty()) {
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
    // Apollo creates it at the resolution and refresh rate the client asks for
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

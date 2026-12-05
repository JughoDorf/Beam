/**
 * @file src/beam/displays.cpp
 * @brief Definitions for the Beam view of the host's displays.
 */
// standard includes
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <new>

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
#ifdef BEAM_RUST_HOST
  #include "src/beam/display_catalogue_rust.h"
#endif
#ifdef _WIN32
  #include "src/platform/windows/virtual_display.h"
#endif

namespace beam::displays {
  namespace {
    /** @brief Whether the virtual screen driver (SudoVDA) is working. */
    bool virtual_available() {
#ifdef _WIN32
      return VDISPLAY::ensureDriver() == VDISPLAY::DRIVER_STATUS::OK;
#else
      return false;
#endif
    }
  }  // namespace

#ifdef BEAM_RUST_HOST
  namespace {
    rust::Access access_view(const users::user_t &user) {
      return {&user.displays, user.displays.size(), [](const void *ids, std::size_t index) noexcept {
        const auto &allowed = *static_cast<const std::vector<std::string> *>(ids);
        return server_info::view(allowed[index]);
      }, user.enabled, user.control};
    }

    double refresh_value(const display_device::FloatingPoint &rate) {
      if (const auto *floating = std::get_if<double>(&rate)) {
        return *floating;
      }
      const auto &rational = std::get<display_device::Rational>(rate);
      return rational.m_denominator ? static_cast<double>(rational.m_numerator) / rational.m_denominator : 0.0;
    }

    std::string copy_text(server_info::Text text) {
      return text.len ? std::string(text.data, text.len) : std::string {};
    }

    std::vector<display_t> query(rust::Request request) {
      // libdisplaydevice supplies the Windows device IDs used in saved profiles.
      // Its snapshot stays alive until Rust finishes visiting the catalogue.
      const auto devices = request.mode == rust::Mode::virtual_entry
        ? display_device::EnumeratedDeviceList {}
        : display_device::enumerate_devices();
      std::vector<rust::Device> input;
      input.reserve(devices.size());
      for (const auto &device : devices) {
        if (const auto &info = device.m_info) {
          input.push_back({
            .id = server_info::view(device.m_device_id),
            .capture = server_info::view(device.m_display_name),
            .refresh = refresh_value(info->m_refresh_rate),
            .width = static_cast<int>(info->m_resolution.m_width),
            .height = static_cast<int>(info->m_resolution.m_height),
            .x = info->m_origin_point.m_x,
            .y = info->m_origin_point.m_y,
            .primary = info->m_primary,
          });
        }
      }
      const bool active_virtual = request.mode != rust::Mode::virtual_entry && proc::proc.virtual_display;
      const auto virtual_name = active_virtual ? proc::capture_display_name() : std::string {};
      if (active_virtual) {
        request.virtual_source = server_info::view(virtual_name);
      }
      std::vector<display_t> result;
      const bool ok = rust::beam_display_catalogue(input.data(), input.size(), &request, &result,
        [](void *context, const rust::Display *entry) noexcept {
          auto &displays = *static_cast<std::vector<display_t> *>(context);
          try {
            displays.push_back({
              .id = copy_text(entry->id),
              .capture_name = copy_text(entry->capture),
              .name = copy_text(entry->name),
              .number = entry->number,
              .width = entry->width,
              .height = entry->height,
              .refresh = entry->refresh,
              .primary = entry->primary,
              .app_id = entry->app,
              .x = entry->x,
              .y = entry->y,
              .is_virtual = entry->virtual_screen,
            });
            return true;
          } catch (...) {
            return false;
          }
        });
      if (!ok) {
        throw std::bad_alloc {};
      }
      return result;
    }

    std::optional<display_t> find_display(rust::Request request) {
      auto displays = query(request);
      if (displays.empty()) {
        return std::nullopt;
      }
      return std::move(displays.front());
    }
  }  // namespace

  std::vector<display_t> list() {
    return query({.mode = rust::Mode::physical});
  }

  display_t virtual_entry() {
    return find_display({.mode = rust::Mode::virtual_entry}).value();
  }

  bool allowed(const users::user_t &user, const display_t &display) {
    const auto access = access_view(user);
    return rust::beam_display_allowed(&access, server_info::view(display.id), display.is_virtual);
  }

  std::vector<display_t> list_for(const users::user_t &user) {
    if (!user.enabled) {
      return {};
    }
    const auto access = access_view(user);
    return query({.mode = rust::Mode::for_user, .access = &access, .virtual_ready = user.control && virtual_available()});
  }

  std::optional<display_t> find_app(int app_id) {
    return find_display({.mode = rust::Mode::by_app, .app = app_id});
  }

  std::optional<display_t> find_capture(std::string_view capture_name) {
    return find_display({.mode = rust::Mode::by_capture, .capture = server_info::view(capture_name)});
  }

  int app_id_of(std::string_view device_id) {
    return rust::beam_display_app_id(server_info::view(device_id));
  }
#else
  std::vector<display_t> list() {
    struct entry_t {
      display_t display;
      int x = 0;
      int y = 0;
    };



    std::vector<entry_t> entries;
    const auto virtual_name = proc::proc.virtual_display ? proc::capture_display_name() : std::string {};
    for (const auto &device : display_device::enumerate_devices()) {
      // Only active displays can be captured.
      if (!device.m_info || device.m_display_name.empty()) {
        continue;
      }
      // The virtual screen Beam created for the stream has its own entry
      if (device.m_display_name == virtual_name) {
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
    if (user.enabled && user.control && virtual_available()) {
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
    const auto virtual_name = proc::proc.virtual_display ? proc::capture_display_name() : std::string {};
    if (!virtual_name.empty() && (capture_name.empty() || capture_name == VIRTUAL_ID || capture_name == virtual_name)) {
      for (const auto &device : display_device::enumerate_devices()) {
        if (!device.m_info || device.m_display_name != virtual_name) continue;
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
#endif
}  // namespace beam::displays

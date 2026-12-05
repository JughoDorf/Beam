#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace beam::server_info {
  struct Text {
    const char *data;
    std::size_t len;
  };

  inline Text view(std::string_view text) noexcept {
    return {text.data(), text.size()};
  }

  struct Device {
    Text name;
    std::uint32_t permissions;
    std::int32_t display;
    bool guest;
    bool has_unique_id;
    bool virtual_driver_ready;
  };

  struct Snapshot {
    Text hostname;
    Text app_version;
    Text gfe_version;
    Text unique_id;
    Text local_address;
    const Text *commands;
    std::size_t command_count;
    const Device *device;
    std::int32_t session_count;
    std::uint16_t https_port;
    std::uint16_t http_port;
    std::int32_t hevc_mode;
    std::int32_t av1_mode;
    bool yuv444[3];
    bool independent_displays;
    std::int32_t max_bitrate;
    bool video_profile_available;
    bool software_encoder;
    bool adaptive_video_rate;
  };

  struct Display {
    Text name;
    std::int32_t id;
    std::int32_t number;
    std::int32_t width;
    std::int32_t height;
    std::int32_t refresh;
    std::int32_t x;
    std::int32_t y;
    bool primary;
    bool virtual_screen;
  };

  using Output = bool (*)(void *, const char *, std::size_t) noexcept;

  extern "C" bool beam_server_info_write(
    const Snapshot *snapshot,
    void *context,
    Output output
  );

  extern "C" bool beam_app_list_write(
    const Display *displays, std::size_t count, bool allowed, bool hdr,
    void *context, Output output
  );
}  // namespace beam::server_info

#pragma once

#include <cstdint>

#include "server_info_rust.h"

namespace beam::launch {
  struct Query {
    server_info::Text mode;
    server_info::Text key;
    server_info::Text key_id;
    server_info::Text core_version;
    server_info::Text local_audio;
    server_info::Text surround_info;
    server_info::Text gamepad_map;
    server_info::Text scale;
    server_info::Text sops;
    server_info::Text hdr;
    server_info::Text virtual_display;
    server_info::Text recovery_kbps;
    bool remote;
    bool use_requested_audio;
    bool host_audio;
    bool force_virtual;
  };

  struct Prepared {
    std::uint8_t key[16];
    std::uint8_t iv[16];
    char ping_payload[16];
    std::uint32_t id;
    std::uint32_t control_data;
    std::int32_t width;
    std::int32_t height;
    std::int32_t fps;
    std::int32_t surround_info;
    std::int32_t gamepad_map;
    std::uint32_t scale;
    std::int32_t recovery_kbps;
    bool host_audio;
    bool rtsp_encrypted;
    bool sops;
    bool hdr;
    bool virtual_display;
  };

  extern "C" std::uint16_t beam_launch_prepare(const Query *query, Prepared *output);
}  // namespace beam::launch

#pragma once

#include <cstddef>
#include <cstdint>

#include "server_info_rust.h"

namespace beam::rtsp {
  inline constexpr std::size_t request_capacity = 4096;

  struct span {
    std::size_t offset, length;
  };

  struct request {
    span command, target, host, payload;
    std::int32_t sequence;
  };

  struct announce_settings {
    std::int32_t channels, channel_mask, audio_packet_duration, audio_quality;
    std::int32_t control_protocol, packet_size, min_fec_packets, moonlight_flags;
    std::int32_t audio_qos, video_qos, encryption, legacy_flags;
    std::int32_t height, width, fps, bitrate, slices, reference_frames;
    std::int32_t colorspace, video_format, dynamic_range, chroma, intra_refresh, configured_bitrate;
  };
  static_assert(sizeof(announce_settings) == 24 * sizeof(std::int32_t));

  struct rate_request {
    std::int32_t announced_fps, launch_fps_milli, legacy_kbps, configured_kbps, max_kbps;
    std::int32_t fec_percent, audio_channels, software_fps_cap, recovery_kbps;
    bool limit_framerate, high_quality_audio;
  };

  struct stream_rate {
    std::int32_t fps, encoder_fps_milli, requested_kbps, budget_kbps, ceiling_kbps, encoder_kbps, audio_kbps, warp_factor;
  };

  static_assert(sizeof(rate_request) == 40 && sizeof(stream_rate) == 32);

  struct response_header {
    const char *name;
    const char *value;
  };

  struct reply;

  struct address {
    std::uint8_t bytes[16];
    std::uint32_t scope;
    bool ipv6;
  };

  struct launch_lease {
    void *owner;
    std::uint8_t key[16];
    bool encrypted;
  };

  struct server_callbacks {
    bool (*acquire)(void *context, launch_lease *);
    void (*release)(void *owner);
    void (*dispatch)(void *context, void *owner, const address *peer, const address *local,
      const char *buffer, const request *, reply *);
    std::uint32_t (*maintenance)(void *context);
    void (*cleanup)(void *context);
  };

  struct listener;

  struct sessions;

  struct session_query {
    server_info::Text uuid;
    server_info::Text channel {};
    bool by_channel {};
  };

  static_assert(sizeof(void *) != 8 || sizeof(session_query) == 40);

  struct session_operations {
    void (*release)(void *owner);
    bool (*stopping)(void *owner);
    void (*retire)(void *owner);
  };

  struct describe_video {
    std::uint32_t features, encryption_supported, encryption_requested;
    bool reference_invalidation, hevc, av1;
  };

  struct describe_audio {
    std::uint8_t channels, streams, coupled;
    bool rotate_mapping;
    std::uint8_t mapping[8];
  };
  static_assert(sizeof(describe_video) == 16 && sizeof(describe_audio) == 12);

  struct audio_layout {
    std::int32_t channels, streams, coupled;
    std::uint8_t mapping[8];
  };

  extern "C" {
    bool beam_rtsp_surround_layout(std::int32_t, const char *, std::size_t, audio_layout *);
    std::size_t beam_rtsp_describe(char *, std::size_t, const describe_video *, const describe_audio *,
      const char *, std::size_t);
    bool beam_rtsp_announce(const char *, std::size_t, announce_settings *);
    bool beam_rtsp_rate(const rate_request *, stream_rate *);
    bool beam_rtsp_reply_write(reply *, std::uint16_t, const char *, std::int32_t,
      const response_header *, std::size_t, const char *, std::size_t, const std::uint8_t *, std::uint32_t *);
    listener *beam_rtsp_server_new();
    void beam_rtsp_server_free(listener *);
    std::int32_t beam_rtsp_server_bind(const listener *, bool ipv4_only, std::uint16_t port);
    std::int32_t beam_rtsp_server_run(const listener *, void *context, const server_callbacks *);
    void beam_rtsp_server_wake(const listener *);
    void beam_rtsp_server_stop(const listener *);
    sessions *beam_rtsp_sessions_new(const session_operations *);
    void beam_rtsp_sessions_free(sessions *);
    std::size_t beam_rtsp_sessions_insert(const sessions *, std::uintptr_t id, void *owner,
      server_info::Text uuid, server_info::Text channel);
    std::size_t beam_rtsp_sessions_count(const sessions *);
    void beam_rtsp_sessions_visit(const sessions *, const session_query *, void *context,
      bool (*visit)(void *, void *, const char *, std::size_t));
    void beam_rtsp_sessions_clear(const sessions *, bool all);
  }
}

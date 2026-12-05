#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include <boost/asio/ip/address.hpp>

namespace beam {
  struct video_frame_spec {
    std::uint32_t index;
    std::uint32_t sequence;
    std::uint32_t timestamp;
    std::uint32_t stride;
    std::uint32_t fec_percentage;
    std::uint32_t min_parity;
    std::uint32_t pacing_kbps;
    std::uint32_t pacing_fps;
    std::uint16_t latency;
    std::uint8_t frame_type;
    bool has_timestamp;
    bool measure;
  };

  enum class video_send_status : std::uint32_t {
    packetization_failed,
    encryption_failed,
    complete,
  };

  struct video_frame_report {
    std::size_t bytes;
    std::size_t requested_blocks;
    std::uint64_t fec_max_ns;
    std::uint64_t send_max_ns;
    std::uint32_t blocks;
    std::uint32_t packets;
    std::uint32_t failed_packets;
    std::uint32_t timestamp;
    std::uint32_t last_fec_percentage;
    std::uint32_t timer_error;
    std::int32_t socket_error;
    video_send_status status;
  };

  static_assert(sizeof(video_frame_spec) == 40 && sizeof(video_frame_report) == 64);
}  // namespace beam

extern "C" {
  void *beam_video_sender_create();
  void beam_video_sender_free(void *sender);
}

namespace platf {
  beam::video_frame_report send_video_frame(void *sender, void *cipher, std::uintptr_t socket,
    const boost::asio::ip::address &target_address, std::uint16_t target_port,
    const boost::asio::ip::address &source_address, std::string_view payload, const beam::video_frame_spec &spec);
}

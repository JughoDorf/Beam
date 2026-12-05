#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

#include "media_handshake.h"

struct beam_media_io;

extern "C" {
  enum class beam_media_io_operation : std::uint8_t {
    open_video, open_audio, receiver, receive_video, receive_audio, video_send_buffer,
  };
  using beam_media_io_log = void (*)(beam_media_io_operation, std::int32_t error) noexcept;

  beam_media_io *beam_media_io_open(bool ipv6, std::uint16_t video_port, std::uint16_t audio_port, beam_media_io_log log);
  void beam_media_io_stop(beam_media_io *);
  void beam_media_io_free(beam_media_io *);
  std::uintptr_t beam_media_io_socket(const beam_media_io *, bool video);
  void beam_media_io_add(const beam_media_io *, const char *token, std::size_t length,
    const beam_media_peer *legacy_address, const void *video, const void *audio);
  void beam_media_io_remove(const beam_media_io *, bool video, const void *handshake);
}

namespace beam::streaming {
  class media_io {
  public:
    bool open(bool ipv6, std::uint16_t video_port, std::uint16_t audio_port, beam_media_io_log log) {
      storage.reset(beam_media_io_open(ipv6, video_port, audio_port, log));
      return bool(storage);
    }

    void stop() { beam_media_io_stop(storage.get()); }
    std::uintptr_t socket(bool video) const { return beam_media_io_socket(storage.get(), video); }

    void add(std::string_view token, const std::optional<boost::asio::ip::address> &legacy,
      const media_handshake &video, const media_handshake &audio) const {
      beam_media_peer address {};
      if (legacy && legacy->is_v6()) {
        const auto v6 = legacy->to_v6();
        address.address = v6.to_bytes();
        address.scope_id = v6.scope_id();
        address.ipv6 = 1;
      } else if (legacy) {
        const auto v4 = legacy->to_v4().to_bytes();
        std::copy(v4.begin(), v4.end(), address.address.begin());
      }
      beam_media_io_add(storage.get(), token.data(), token.size(), legacy ? &address : nullptr, video.handle(), audio.handle());
    }

    void remove(bool video, const media_handshake &handshake) const {
      beam_media_io_remove(storage.get(), video, handshake.handle());
    }

  private:
    std::unique_ptr<beam_media_io, decltype(&beam_media_io_free)> storage {nullptr, beam_media_io_free};
  };
}  // namespace beam::streaming

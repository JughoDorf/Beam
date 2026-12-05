#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>

#include <boost/asio/ip/udp.hpp>

#ifdef BEAM_RUST_HOST
struct beam_media_peer {
  std::array<std::uint8_t, 16> address;
  std::uint32_t scope_id;
  std::uint16_t port;
  std::uint8_t ipv6;
};
static_assert(sizeof(beam_media_peer) == 24);

extern "C" {
  const void *beam_media_handshake_create();
  void beam_media_handshake_free(const void *handshake);
  void beam_media_handshake_cancel(const void *handshake);
  std::uint8_t beam_media_handshake_wait(const void *handshake, std::uint32_t timeout_ms, beam_media_peer *peer);
}
#else
  #include <condition_variable>
  #include <mutex>
  #include <optional>
#endif

namespace beam::streaming {
  enum class media_handshake_result : std::uint8_t { received, cancelled, timed_out };

  class media_handshake {
  public:
#ifdef BEAM_RUST_HOST
    const void *handle() const { return handle_.get(); }
#else
    void offer(const boost::asio::ip::udp::endpoint &peer) {
      std::lock_guard lock {mutex_};
      if (!cancelled_ && !peer_) {
        peer_ = peer;
        changed_.notify_one();
      }
    }
#endif

    void cancel() {
#ifdef BEAM_RUST_HOST
      beam_media_handshake_cancel(handle_.get());
#else
      std::lock_guard lock {mutex_};
      cancelled_ = true;
      changed_.notify_one();
#endif
    }

    media_handshake_result wait(boost::asio::ip::udp::endpoint &peer, std::chrono::milliseconds timeout) {
      using namespace boost::asio::ip;
#ifdef BEAM_RUST_HOST
      beam_media_peer wire {};
      const auto result = static_cast<media_handshake_result>(
        beam_media_handshake_wait(handle_.get(), timeout.count(), &wire));
      if (result == media_handshake_result::received) {
        if (wire.ipv6) {
          peer = udp::endpoint(address_v6(wire.address, wire.scope_id), wire.port);
        } else {
          address_v4::bytes_type bytes {};
          std::copy_n(wire.address.begin(), bytes.size(), bytes.begin());
          peer = udp::endpoint(address_v4(bytes), wire.port);
        }
      }
      return result;
#else
      std::unique_lock lock {mutex_};
      changed_.wait_for(lock, timeout, [this]() { return cancelled_ || peer_.has_value(); });
      if (cancelled_) return media_handshake_result::cancelled;
      if (!peer_) return media_handshake_result::timed_out;
      peer = *peer_;
      return media_handshake_result::received;
#endif
    }

  private:
#ifdef BEAM_RUST_HOST
    std::unique_ptr<const void, decltype(&beam_media_handshake_free)> handle_ {beam_media_handshake_create(), beam_media_handshake_free};
#else
    std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<boost::asio::ip::udp::endpoint> peer_;
    bool cancelled_ = false;
#endif
  };
}  // namespace beam::streaming

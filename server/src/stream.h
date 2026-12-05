/**
 * @file src/stream.h
 * @brief Declarations for the streaming protocols.
 */
#pragma once

// standard includes
#include <utility>
#include <array>
#include <string>
#include <vector>

// lib includes
#include <boost/asio.hpp>

// local includes
#include "audio.h"
#include "crypto.h"
#include "video.h"

namespace stream {
  constexpr auto VIDEO_STREAM_PORT = 9;
  constexpr auto CONTROL_PORT = 10;
  constexpr auto AUDIO_STREAM_PORT = 11;

  struct session_t;

  struct config_t {
    audio::config_t audio;
    video::config_t monitor;

    int packetsize;
    int minRequiredFecPackets;
    int mlFeatureFlags;
    int controlProtocolType;
    int audioQosType;
    int videoQosType;

    uint32_t encryptionFlagsEnabled;

    std::optional<int> gcmap;
  };

  namespace session {
    /** @brief Number of running stream sessions, without taking RTSP locks. */
    unsigned int running_count();
    std::array<unsigned, 3> codec_counts();
    /** @brief Copy active account/device labels; no RTSP or platform UI locks. */
    std::vector<std::string> connected_users();
    enum class state_e : int {
      STOPPED,  ///< The session is stopped
      STOPPING,  ///< The session is stopping
      STARTING,  ///< The session is starting
      RUNNING,  ///< The session is running
      STOPPING_GRACEFULLY,  ///< The control thread should send a termination message
    };

    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session);
    std::string_view uuid(const session_t &session);
    std::string_view channel(const session_t &session);
    bool channel_match(const session_t &session, std::string_view channel);
    bool drawing_allowed(const session_t &session);
    std::shared_ptr<beam::screens::capture_target_t> capture_target(const session_t &session);
    bool uuid_match(const session_t& session, const std::string_view& uuid);
    /** @brief Read the effective rights of this stream, including the client's view-only choice. */
    crypto::PERM permissions(const session_t &session);
    /** @brief Change the client's view-only choice without changing the account's rights. */
    void set_view_only(session_t &session, bool view, crypto::PERM account_permissions);
    /** @brief Stream-owned network feedback; never returns another device's session. */
    std::shared_ptr<beam::network::state_t> network_state(const session_t &session);
    std::uint32_t input_queue_delay(const session_t &session, std::uint64_t &samples, bool &capped);
    bool update_device_info(session_t& session, const std::string& name, const crypto::PERM& newPerm);
    int start(session_t &session, const boost::asio::ip::address &remote_address,
      const boost::asio::ip::address &local_address);
    void stop(session_t &session);
    void graceful_stop(session_t& session);
    void join(session_t &session);
    state_e state(session_t &session);
  }  // namespace session
}  // namespace stream

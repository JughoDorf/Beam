/**
 * @file src/stream.cpp
 * @brief Definitions for the streaming protocols.
 */

// standard includes
#include <atomic>
#include <format>
#include <fstream>
#include <future>
#include <queue>
#include <stdexcept>
#include <system_error>

// lib includes
#include <boost/endian/arithmetic.hpp>
#include <openssl/err.h>

extern "C" {
  // clang-format off
#include <moonlight-common-c/src/Limelight-internal.h>
#include "rswrapper.h"
  // clang-format on
}

// local includes
#include "config.h"
#include "crypto.h"
#include "display_device.h"
#include "globals.h"
#include "input.h"
#include "logging.h"
#include "network.h"
#include "platform/common.h"
#include "process.h"
#include "stream.h"
#include "beam/connections.h"
#include "beam/media_handshake.h"
#include "beam/users.h"
#include "src/beam/access.h"
#ifdef BEAM_RUST_HOST
#include "src/beam/audio_packets_rust.h"
#include "src/beam/control_cipher_rust.h"
#include "src/beam/control_dispatch_rust.h"
#include "src/beam/control_sessions_rust.h"
#include "src/beam/media_io_rust.h"
#include "src/beam/media_queue_rust.h"
#include "src/beam/session_rust.h"
#ifdef _WIN32
#include "src/beam/stream_tuning_rust.h"
#endif
#include "src/beam/video_cipher_rust.h"
#include "src/beam/video_send_rust.h"
#endif
#include "sync.h"
#include "system_tray.h"
#include "thread_safe.h"
#include "utility.h"

#define IDX_START_A 0
#define IDX_START_B 1
#define IDX_INVALIDATE_REF_FRAMES 2
#define IDX_LOSS_STATS 3
#define IDX_INPUT_DATA 5
#define IDX_RUMBLE_DATA 6
#define IDX_TERMINATION 7
#define IDX_PERIODIC_PING 8
#define IDX_REQUEST_IDR_FRAME 9
#define IDX_ENCRYPTED 10
#define IDX_HDR_MODE 11
#define IDX_RUMBLE_TRIGGER_DATA 12
#define IDX_SET_MOTION_EVENT 13
#define IDX_SET_RGB_LED 14
#define IDX_EXEC_SERVER_CMD 15
#define IDX_SET_CLIPBOARD 16
#define IDX_FILE_TRANSFER_NONCE_REQUEST 17
#define IDX_SET_ADAPTIVE_TRIGGERS 18

static const short packetTypes[] = {
  0x0305,  // Start A
  0x0307,  // Start B
  0x0301,  // Invalidate reference frames
  0x0201,  // Loss Stats
  0x0204,  // Frame Stats (unused)
  0x0206,  // Input data
  0x010b,  // Rumble data
  0x0109,  // Termination
  0x0200,  // Periodic Ping
  0x0302,  // IDR frame
  0x0001,  // fully encrypted
  0x010e,  // HDR mode
  0x5500,  // Rumble triggers (Sunshine protocol extension)
  0x5501,  // Set motion event (Sunshine protocol extension)
  0x5502,  // Set RGB LED (Sunshine protocol extension)
  0x3000,  // Execute Server Command (Beam protocol extension)
  0x3001,  // Set Clipboard (Beam protocol extension)
  0x3002,  // File transfer nonce request (Beam protocol extension)
  0x5503,  // Set Adaptive triggers (Sunshine protocol extension)
};

namespace asio = boost::asio;
namespace sys = boost::system;

using asio::ip::tcp;
using asio::ip::udp;

using namespace std::literals;

namespace stream {

#pragma pack(push, 1)

  struct video_short_frame_header_t {
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    std::uint8_t headerType;  // Always 0x01 for short headers

    // Sunshine extension
    // Frame processing latency, in 1/10 ms units
    //     zero when the frame is repeated or there is no backend implementation
    boost::endian::little_uint16_at frame_processing_latency;

    // Currently known values:
    // 1 = Normal P-frame
    // 2 = IDR-frame
    // 4 = P-frame with intra-refresh blocks
    // 5 = P-frame after reference frame invalidation
    std::uint8_t frameType;

    // Length of the final packet payload for codecs that cannot handle
    // zero padding, such as AV1 (Sunshine extension).
    boost::endian::little_uint16_at lastPayloadLen;

    std::uint8_t unknown[2];
  };

  static_assert(
    sizeof(video_short_frame_header_t) == 8,
    "Short frame header must be 8 bytes"
  );

  struct video_packet_raw_t {
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    RTP_PACKET rtp;
    char reserved[4];

    NV_VIDEO_PACKET packet;
  };

#ifdef BEAM_RUST_HOST
  static_assert(sizeof(video_packet_raw_t) == 32 && offsetof(video_packet_raw_t, packet) == 16);
  static_assert(MAX_RTP_HEADER_SIZE == 16 && sizeof(NV_VIDEO_PACKET) == 16);
  static_assert(offsetof(RTP_PACKET, sequenceNumber) == 2 && offsetof(RTP_PACKET, timestamp) == 4);
  static_assert(offsetof(NV_VIDEO_PACKET, streamPacketIndex) == 0 && offsetof(NV_VIDEO_PACKET, frameIndex) == 4);
  static_assert(offsetof(NV_VIDEO_PACKET, flags) == 8 && offsetof(NV_VIDEO_PACKET, multiFecFlags) == 10 &&
                offsetof(NV_VIDEO_PACKET, multiFecBlocks) == 11 && offsetof(NV_VIDEO_PACKET, fecInfo) == 12);
#endif

  struct video_packet_enc_prefix_t {
    std::uint8_t iv[12];  // 12-byte IV is ideal for AES-GCM
    std::uint32_t frameNumber;
    std::uint8_t tag[16];
  };
#ifdef BEAM_RUST_HOST
  static_assert(sizeof(video_packet_enc_prefix_t) == 32 && offsetof(video_packet_enc_prefix_t, frameNumber) == 12 &&
                offsetof(video_packet_enc_prefix_t, tag) == 16);
#endif

#ifndef BEAM_RUST_HOST
  struct audio_packet_t {
    RTP_PACKET rtp;
  };
#endif

  struct control_header_v2 {
    std::uint16_t type;
    std::uint16_t payloadLength;

    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }
  };

  struct control_terminate_t {
    control_header_v2 header;

    std::uint32_t ec;
  };

  struct control_rumble_t {
    control_header_v2 header;

    std::uint32_t useless;

    std::uint16_t id;
    std::uint16_t lowfreq;
    std::uint16_t highfreq;
  };

  struct control_rumble_triggers_t {
    control_header_v2 header;

    std::uint16_t id;
    std::uint16_t left;
    std::uint16_t right;
  };

  struct control_set_motion_event_t {
    control_header_v2 header;

    std::uint16_t id;
    std::uint16_t reportrate;
    std::uint8_t type;
  };

  struct control_set_rgb_led_t {
    control_header_v2 header;

    std::uint16_t id;
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
  };

  struct control_adaptive_triggers_t {
    control_header_v2 header;

    std::uint16_t id;
    /**
     * 0x04 - Right trigger
     * 0x08 - Left trigger
     */
    std::uint8_t event_flags;
    std::uint8_t type_left;
    std::uint8_t type_right;
    std::uint8_t left[DS_EFFECT_PAYLOAD_SIZE];
    std::uint8_t right[DS_EFFECT_PAYLOAD_SIZE];
  };

  struct control_hdr_mode_t {
    control_header_v2 header;

    std::uint8_t enabled;

    // Sunshine protocol extension
    SS_HDR_METADATA metadata;
  };

  typedef struct control_encrypted_t {
    std::uint16_t encryptedHeaderType;  // Always LE 0x0001
    std::uint16_t length;  // sizeof(seq) + 16 byte tag + secondary header and data

    // seq is accepted as an arbitrary value in Moonlight
    std::uint32_t seq;  // Monotonically increasing sequence number (used as IV for AES-GCM)

    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    // encrypted control_header_v2 and payload data follow
  } *control_encrypted_p;

#ifndef BEAM_RUST_HOST
  struct audio_fec_packet_t {
    RTP_PACKET rtp;
    AUDIO_FEC_HEADER fecHeader;
  };
#endif

#pragma pack(pop)

#ifndef BEAM_RUST_HOST
  constexpr auto audio_shard_capacity = crypto::cipher::round_to_pkcs7_padded(2048);

  // return bytes written on success
  // return -1 on error
  static inline int encode_audio(bool encrypted, const audio::buffer_t &plaintext, uint8_t *destination, crypto::aes_t &iv, crypto::cipher::cbc_t &cbc) {
    // If encryption isn't enabled
    if (!encrypted) {
      std::copy(std::begin(plaintext), std::end(plaintext), destination);
      return plaintext.size();
    }

    return cbc.encrypt(std::string_view {(char *) std::begin(plaintext), plaintext.size()}, destination, &iv);
  }
#endif

#ifndef BEAM_RUST_HOST
  class ping_routes_t {
  public:
    void add(const std::string &payload, std::optional<asio::ip::address> legacy_address,
             beam::streaming::media_handshake &handshake) {
      std::lock_guard lock {mutex_};
      if (!payload.empty()) by_payload_.emplace(payload, &handshake);
      if (legacy_address) by_address_.emplace(*legacy_address, &handshake);
    }

    void remove(const std::string &payload, std::optional<asio::ip::address> legacy_address,
                beam::streaming::media_handshake &handshake) {
      std::lock_guard lock {mutex_};
      if (!payload.empty()) erase(by_payload_, payload, handshake);
      if (legacy_address) erase(by_address_, *legacy_address, handshake);
    }

    void receive(const udp::endpoint &peer, std::string_view data) {
      std::lock_guard lock {mutex_};
      if (data == "PING"sv) {
        const auto route = by_address_.find(peer.address());
        if (route != by_address_.end()) route->second->offer(peer);
      } else if (data.size() >= sizeof(SS_PING)) {
        const auto payload = data.substr(offsetof(SS_PING, payload), sizeof(SS_PING::payload));
        const auto route = by_payload_.find(payload);
        if (route != by_payload_.end()) route->second->offer(peer);
      }
    }

  private:
    template<class Map, class Key>
    static void erase(Map &routes, const Key &key, beam::streaming::media_handshake &handshake) {
      const auto [first, last] = routes.equal_range(key);
      const auto route = std::find_if(first, last, [&](const auto &entry) { return entry.second == &handshake; });
      if (route != last) routes.erase(route);
    }

    std::mutex mutex_;
    std::multimap<asio::ip::address, beam::streaming::media_handshake *> by_address_;
    std::multimap<std::string, beam::streaming::media_handshake *, std::less<>> by_payload_;
  };
#else
  static_assert(sizeof(SS_PING) == 20 && offsetof(SS_PING, payload) == 0 && sizeof(SS_PING::payload) == 16);
#endif

  class control_server_t {
  public:
    int bind(net::af_e address_family, std::uint16_t port) {
      _host = net::host_create(address_family, _addr, port);

      return !(bool) _host;
    }

    // Get session associated with address.
    // If none are found, try to find a session not yet claimed. (It will be marked by a port of value 0
    // If none of those are found, return nullptr
    session_t *get_session(const net::peer_t peer, uint32_t connect_data, bool connecting);

    // Circular dependency:
    //   iterate refers to session
    //   session refers to broadcast_ctx_t
    //   broadcast_ctx_t refers to control_server_t
    // Therefore, iterate is implemented further down the source file
    void iterate(std::chrono::milliseconds timeout);

#ifndef BEAM_RUST_HOST
    /**
     * @brief Call the handler for a given control stream message.
     * @param type The message type.
     * @param session The session the message was received on.
     * @param payload The payload of the message.
     * @param reinjected `true` if this message is being reprocessed after decryption.
     */
    void call(std::uint16_t type, session_t *session, const std::string_view &payload, bool reinjected);

    void map(uint16_t type, std::function<void(session_t *, const std::string_view &)> cb) {
      _map_type_cb.emplace(type, std::move(cb));
    }
#endif

    int send(const std::string_view &payload, net::peer_t peer) {
      auto packet = enet_packet_create(payload.data(), payload.size(), ENET_PACKET_FLAG_RELIABLE);
      if (enet_peer_send(peer, 0, packet)) {
        enet_packet_destroy(packet);

        return -1;
      }

      return 0;
    }

    void flush() {
      enet_host_flush(_host.get());
    }

#ifdef BEAM_RUST_HOST
    std::unique_ptr<beam_control_decoder, decltype(&beam_control_dispatch_free)> decoder {
      beam_control_dispatch_create(), beam_control_dispatch_free};
    std::unique_ptr<beam_control_hub, decltype(&beam_control_hub_free)> sessions {
      beam_control_hub_create(), beam_control_hub_free};
#else
    std::unordered_map<std::uint16_t, std::function<void(session_t *, const std::string_view &)>> _map_type_cb;
    // All active sessions (including those still waiting for a peer to connect)
    sync_util::sync_t<std::vector<session_t *>> _sessions;
    bool accepting_sessions = true;  // Guarded by _sessions.

    // ENet peer to session mapping for sessions with a peer connected
    sync_util::sync_t<std::map<net::peer_t, session_t *>> _peer_to_session;
#endif

    ENetAddress _addr;
    net::host_t _host;
  };

  struct broadcast_ctx_t {
#ifdef BEAM_RUST_HOST
    beam::streaming::media_io media;
    beam::media_queue video_packets {[](void *data) noexcept { delete static_cast<video::packet_raw_t *>(data); }, true};
    beam::media_queue audio_packets {[](void *data) noexcept { delete[] static_cast<std::uint8_t *>(data); }};
#else
    struct receive_t {
      udp::endpoint peer;
      std::array<char, 2048> buffer;
      std::function<void(const boost::system::error_code &, size_t)> completed;
    };

    ping_routes_t video_pings;
    ping_routes_t audio_pings;
    receive_t video_receive;
    receive_t audio_receive;

    std::thread recv_thread;

    asio::io_context io_context;

    udp::socket video_sock {io_context};
    udp::socket audio_sock {io_context};
#endif

    std::thread video_thread;
    std::thread audio_thread;
    std::thread control_thread;

    control_server_t control_server;
  };

  struct session_t {
    config_t config;

    safe::mail_t mail;

    std::shared_ptr<input::input_t> input;

    std::thread audioThread;
    std::thread videoThread;

#ifndef BEAM_RUST_HOST
    std::chrono::steady_clock::time_point pingTimeout;
#endif

    safe::shared_t<broadcast_ctx_t>::ptr_t broadcast_ref;

    boost::asio::ip::address rtsp_local_address;
    boost::asio::ip::address control_local_address;
    std::atomic_bool control_local_address_ready {false};

    boost::asio::ip::address source_address() const {
      return control_local_address_ready.load(std::memory_order_acquire) ? control_local_address : rtsp_local_address;
    }

    std::string ping_payload;
    std::optional<asio::ip::address> legacy_ping_address;

    struct {
      beam::streaming::media_handshake handshake;

      std::uint32_t lowseq;
      udp::endpoint peer;

#ifdef BEAM_RUST_HOST
      std::optional<int64_t> last_dequeued_frame;
      bool awaiting_keyframe = true;
      std::chrono::steady_clock::time_point last_queue_refresh {};
#ifdef _WIN32
      bool tuning_frame_sent = false;
#endif
      std::unique_ptr<void, decltype(&beam_video_cipher_free)> cipher {nullptr, beam_video_cipher_free};
#else
      std::optional<crypto::cipher::gcm_t> cipher;
      std::uint64_t gcm_iv_counter;
#endif

      safe::mail_raw_t::event_t<bool> idr_events;
      safe::mail_raw_t::event_t<std::pair<int64_t, int64_t>> invalidate_ref_frames_events;

      std::unique_ptr<platf::deinit_t> qos;
    } video;

    struct {
      beam::streaming::media_handshake handshake;
#ifdef BEAM_RUST_HOST
      std::unique_ptr<void, decltype(&beam_audio_packets_free)> packets {nullptr, beam_audio_packets_free};
#else
      crypto::cipher::cbc_t cipher;
      // First four bytes of the launch IV, interpreted in network byte order.
      std::uint32_t avRiKeyId;
      std::uint16_t sequenceNumber;
      std::uint32_t timestamp;
      util::buffer_t<char> shards;
      util::buffer_t<uint8_t *> shards_p;
      audio_fec_packet_t fec_packet;
#endif
      udp::endpoint peer;
      std::unique_ptr<platf::deinit_t> qos;
    } audio;

    struct {
      crypto::cipher::gcm_t cipher;
#ifdef BEAM_RUST_HOST
      std::unique_ptr<void, decltype(&beam_control_cipher_free)> cipher_v2 {nullptr, beam_control_cipher_free};
#endif
      crypto::aes_t legacy_input_enc_iv;  // Only used when the client doesn't support full control stream encryption
      crypto::aes_t incoming_iv;
      crypto::aes_t outgoing_iv;

      std::uint32_t connect_data;  // Used for new clients with ML_FF_SESSION_ID_V1
      std::string expected_peer_address;  // Only used for legacy clients without ML_FF_SESSION_ID_V1

      net::peer_t peer;
      std::uint32_t seq;

      platf::feedback_queue_t feedback_queue;
      safe::mail_raw_t::event_t<video::hdr_info_t> hdr_queue;
    } control;

    std::uint32_t launch_session_id;
    std::string device_name;
    std::string device_uuid;
    std::string connection_label;  ///< Immutable account/device label captured at launch.
    std::string beam_user;
    bool beam_moonlight = false;
    std::string beam_channel;
    bool beam_auxiliary = false;
    bool beam_gamepad_blocked = false;
    bool beam_notification_silent = false;
    std::atomic<crypto::PERM> permission {crypto::PERM::_no};  ///< Effective session rights shared with HTTP handlers.
    std::atomic<bool> beam_view_only {false};  ///< Client-requested view-only restriction.

    /**
     * @brief Beam: what was sent, for a log line every few seconds.
     */
    struct {
      std::atomic<std::uint64_t> frames {0};
      std::atomic<std::uint64_t> packets {0};
      std::atomic<std::uint64_t> bytes {0};
      std::atomic<std::uint64_t> key_frames {0};
      std::atomic<std::size_t> largest_frame {0};  ///< Bytes of the largest frame since the last log line.
      std::chrono::steady_clock::time_point last_log {};
      std::uint64_t frames_logged = 0;
      std::uint64_t packets_logged = 0;
      std::uint64_t bytes_logged = 0;
      std::uint64_t key_frames_logged = 0;
    } beam_stats;

    std::list<crypto::command_entry_t> do_cmds;
    std::list<crypto::command_entry_t> undo_cmds;

    safe::mail_raw_t::event_t<bool> shutdown_event;
    safe::signal_t controlEnd;

    std::atomic<session::state_e> state {session::state_e::STARTING};
  };

  /**
   * First part of cipher must be struct of type control_encrypted_t
   *
   * returns empty string_view on failure
   * returns string_view pointing to payload data
   */
  template<std::size_t max_payload_size>
  static inline std::string_view encode_control(session_t *session, const std::string_view &plaintext, std::array<std::uint8_t, max_payload_size> &tagged_cipher) {
    static_assert(
      max_payload_size >= sizeof(control_encrypted_t) + sizeof(crypto::cipher::tag_size),
      "max_payload_size >= sizeof(control_encrypted_t) + sizeof(crypto::cipher::tag_size)"
    );

    if (session->config.controlProtocolType != 13) {
      return plaintext;
    }

#ifdef BEAM_RUST_HOST
    if (session->control.cipher_v2) {
      const auto size = beam_control_seal(session->control.cipher_v2.get(), plaintext.data(), plaintext.size(),
                                          tagged_cipher.data(), tagged_cipher.size());
      if (!size) {
        BOOST_LOG(error) << "Couldn't encrypt control data"sv;
        return {};
      }
      return {reinterpret_cast<const char *>(tagged_cipher.data()), size};
    }
#endif
    auto seq = session->control.seq++;

    auto &iv = session->control.outgoing_iv;
    if (session->config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) {
      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'CH' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 control stream messages
      // to be sent to each client before the IV repeats.
      iv.resize(12);
      std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
      iv[10] = 'H';  // Host originated
      iv[11] = 'C';  // Control stream
    } else {
      // Nvidia's old style encryption uses a 16-byte IV
      iv.resize(16);

      iv[0] = (std::uint8_t) seq;
    }

    auto packet = (control_encrypted_p) tagged_cipher.data();

    auto bytes = session->control.cipher.encrypt(plaintext, packet->payload(), &iv);
    if (bytes <= 0) {
      BOOST_LOG(error) << "Couldn't encrypt control data"sv;
      return {};
    }

    std::uint16_t packet_length = bytes + crypto::cipher::tag_size + sizeof(control_encrypted_t::seq);

    packet->encryptedHeaderType = util::endian::little(0x0001);
    packet->length = util::endian::little(packet_length);
    packet->seq = util::endian::little(seq);

    return std::string_view {(char *) tagged_cipher.data(), packet_length + sizeof(control_encrypted_t) - sizeof(control_encrypted_t::seq)};
  }

  int start_broadcast(broadcast_ctx_t &ctx);
  void end_broadcast(broadcast_ctx_t &ctx);

  static auto broadcast = safe::make_shared<broadcast_ctx_t>(start_broadcast, end_broadcast);

  static void attach_control_peer(session_t &session, net::peer_t peer) {
    // RTSP state can be dropped after the control peer is established.
    rtsp_stream::launch_session_clear(session.launch_session_id);
    session.control.peer = peer;

    // Keep the RTSP source for media until a concrete UDP source is known.
    auto local_address = platf::from_sockaddr((sockaddr *) &peer->localAddress.address);
    boost::system::error_code address_error;
    const auto address = boost::asio::ip::make_address(local_address, address_error);
    if (!address_error && !address.is_unspecified()) {
      session.control_local_address = net::normalize_address(address);
      session.control_local_address_ready.store(true, std::memory_order_release);
    }

    const auto [peer_port, peer_address] = platf::from_sockaddr_ex((sockaddr *) &peer->address.address);
    BOOST_LOG(debug) << (session.config.mlFeatureFlags & ML_FF_SESSION_ID_V1 ?
      "Initialized new control stream session by connect data match [v2]"sv :
      "Initialized new control stream session by IP address match [v1]"sv);
    BOOST_LOG(debug) << "Control local address ["sv << local_address << ']';
    BOOST_LOG(debug) << "Control peer address ["sv << peer_address << ':' << peer_port << ']';
  }

  session_t *control_server_t::get_session(const net::peer_t peer, uint32_t connect_data, bool connecting) {
#ifdef BEAM_RUST_HOST
    const auto key = reinterpret_cast<std::uintptr_t>(peer);
    if (!connecting) {
      return reinterpret_cast<session_t *>(beam_control_hub_touch(sessions.get(), key));
    }
    const auto address = platf::from_sockaddr((sockaddr *) &peer->address.address);
    return reinterpret_cast<session_t *>(beam_control_hub_claim(sessions.get(), key, connect_data,
      control_address(address), [](std::uintptr_t handle, std::uintptr_t peer_handle) noexcept {
        auto &session = *reinterpret_cast<session_t *>(handle);
        if (session::state(session) != session::state_e::RUNNING) return false;
        attach_control_peer(session, reinterpret_cast<net::peer_t>(peer_handle));
        return true;
      }));
#else
    {
      // Fast path - look up existing session by peer
      auto lg = _peer_to_session.lock();
      auto it = _peer_to_session->find(peer);
      if (it != _peer_to_session->end()) {
        return it->second;
      }
    }
    if (!connecting) return nullptr;

    // Slow path - process new session
    const auto peer_addr = platf::from_sockaddr((sockaddr *) &peer->address.address);
    auto lg = _sessions.lock();
    for (auto pos = std::begin(*_sessions); pos != std::end(*_sessions); ++pos) {
      auto session_p = *pos;

      // Skip sessions that are already established
      if (session_p->control.peer || session::state(*session_p) != session::state_e::RUNNING) {
        continue;
      }

      // Identify the connection by the unique connect data if the client supports it.
      // Only fall back to IP address matching for clients without session ID support.
      if (session_p->config.mlFeatureFlags & ML_FF_SESSION_ID_V1) {
        if (session_p->control.connect_data != connect_data) {
          continue;
        }
      } else {
        if (session_p->control.expected_peer_address != peer_addr) {
          continue;
        }
      }

      attach_control_peer(*session_p, peer);

      // Insert this into the map for O(1) lookups in the future
      auto ptslg = _peer_to_session.lock();
      _peer_to_session->emplace(peer, session_p);
      return session_p;
    }

    return nullptr;
#endif
  }

#ifdef BEAM_RUST_HOST
  static void apply_control_action(void *context, const beam_control_report *report) noexcept;
#else
  /**
   * @brief Call the handler for a given control stream message.
   * @param type The message type.
   * @param session The session the message was received on.
   * @param payload The payload of the message.
   * @param reinjected `true` if this message is being reprocessed after decryption.
   */
  void control_server_t::call(std::uint16_t type, session_t *session, const std::string_view &payload, bool reinjected) {
    // If we are using the encrypted control stream protocol, drop any messages that come off the wire unencrypted
    if (session->config.controlProtocolType == 13 && !reinjected && type != packetTypes[IDX_ENCRYPTED]) {
      BOOST_LOG(error) << "Dropping unencrypted message on encrypted control stream: "sv << util::hex(type).to_string_view();
      return;
    }

    auto cb = _map_type_cb.find(type);
    if (cb == std::end(_map_type_cb)) {
      BOOST_LOG(debug)
        << "type [Unknown] { "sv << util::hex(type).to_string_view() << " }"sv << std::endl
        << "---data---"sv << std::endl
        << util::hex_vec(payload) << std::endl
        << "---end data---"sv;
    } else {
      cb->second(session, payload);
    }
  }
#endif

  void control_server_t::iterate(std::chrono::milliseconds timeout) {
    ENetEvent event;
    auto res = enet_host_service(_host.get(), &event, timeout.count());

    if (res > 0) {
      auto session = get_session(event.peer, event.data, event.type == ENET_EVENT_TYPE_CONNECT);
      if (!session) {
        if (event.type == ENET_EVENT_TYPE_RECEIVE) {
          enet_packet_destroy(event.packet);
        } else if (event.type == ENET_EVENT_TYPE_CONNECT) {
          BOOST_LOG(warning) << "Rejected connection from ["sv << platf::from_sockaddr((sockaddr *) &event.peer->address.address) << "]: it's not properly set up"sv;
          enet_peer_disconnect_now(event.peer, 0);
        }
        return;
      }

#ifndef BEAM_RUST_HOST
      session->pingTimeout = std::chrono::steady_clock::now() + config::stream.ping_timeout;
#endif

      switch (event.type) {
        case ENET_EVENT_TYPE_RECEIVE:
          {
            net::packet_t packet {event.packet};

#ifdef BEAM_RUST_HOST
            beam_control_dispatch_packet(decoder.get(), session->control.cipher_v2.get(),
              session->config.controlProtocolType == 13, packet->data, packet->dataLength,
              session, apply_control_action);
#else
            if (packet->dataLength < sizeof(std::uint16_t)) {
              break;
            }
            auto type = *(std::uint16_t *) packet->data;
            std::string_view payload {(char *) packet->data + sizeof(type), packet->dataLength - sizeof(type)};

            call(type, session, payload, false);
#endif
          }
          break;
        case ENET_EVENT_TYPE_CONNECT:
          BOOST_LOG(info) << "CLIENT CONNECTED"sv;
          break;
        case ENET_EVENT_TYPE_DISCONNECT:
          BOOST_LOG(info) << "CLIENT DISCONNECTED"sv;
          // No more clients to send video data to ^_^
          if (session->state == session::state_e::RUNNING) {
            session::stop(*session);
          }
          break;
        case ENET_EVENT_TYPE_NONE:
          break;
      }
    }
  }

#ifndef BEAM_RUST_HOST
  namespace fec {
    using rs_t = util::safe_ptr<reed_solomon, [](reed_solomon *rs) {
      reed_solomon_release(rs);
    }>;
    struct fec_t {
      size_t data_shards;
      size_t nr_shards;
      size_t percentage;

      size_t blocksize;
      size_t prefixsize;
      util::buffer_t<char> shards;
      util::buffer_t<char> headers;
      util::buffer_t<uint8_t *> shards_p;

      std::vector<platf::buffer_descriptor_t> payload_buffers;

      char *data(size_t el) {
        return (char *) shards_p[el];
      }

      char *prefix(size_t el) {
        return prefixsize ? &headers[el * prefixsize] : nullptr;
      }

      size_t size() const {
        return nr_shards;
      }
    };

    static fec_t encode(const std::string_view &payload, size_t blocksize, size_t fecpercentage, size_t minparityshards, size_t prefixsize) {
      auto payload_size = payload.size();

      auto pad = payload_size % blocksize != 0;

      auto aligned_data_shards = payload_size / blocksize;
      auto data_shards = aligned_data_shards + (pad ? 1 : 0);
      auto parity_shards = (data_shards * fecpercentage + 99) / 100;

      // increase the FEC percentage for this frame if the parity shard minimum is not met
      if (parity_shards < minparityshards && fecpercentage != 0) {
        parity_shards = minparityshards;
        fecpercentage = (100 * parity_shards) / data_shards;

        BOOST_LOG(verbose) << "Increasing FEC percentage to "sv << fecpercentage << " to meet parity shard minimum"sv << std::endl;
      }
      auto nr_shards = data_shards + parity_shards;

      // If we need to store a zero-padded data shard, allocate that first to
      // to keep the shards in order and reduce buffer fragmentation
      auto parity_shard_offset = pad ? 1 : 0;
      util::buffer_t<char> shards {(parity_shard_offset + parity_shards) * blocksize};
      util::buffer_t<uint8_t *> shards_p {nr_shards};
      std::vector<platf::buffer_descriptor_t> payload_buffers;
      payload_buffers.reserve(2);

      // Point into the payload buffer for all except the final padded data shard
      auto next = std::begin(payload);
      for (auto x = 0; x < aligned_data_shards; ++x) {
        shards_p[x] = (uint8_t *) next;
        next += blocksize;
      }
      payload_buffers.emplace_back(std::begin(payload), aligned_data_shards * blocksize);

      // If the last data shard needs to be zero-padded, we must use the shards buffer
      if (pad) {
        shards_p[aligned_data_shards] = (uint8_t *) &shards[0];

        // GCC doesn't figure out that std::copy_n() can be replaced with memcpy() here
        // and ends up compiling a horribly slow element-by-element copy loop, so we
        // help it by using memcpy()/memset() directly.
        auto copy_len = std::min<size_t>(blocksize, std::end(payload) - next);
        std::memcpy(shards_p[aligned_data_shards], next, copy_len);
        if (copy_len < blocksize) {
          // Zero any additional space after the end of the payload
          std::memset(shards_p[aligned_data_shards] + copy_len, 0, blocksize - copy_len);
        }
      }

      // Add a payload buffer describing the shard buffer
      payload_buffers.emplace_back(std::begin(shards), shards.size());

      if (parity_shards != 0) {
        // Point into our allocated buffer for the parity shards
        for (auto x = 0; x < parity_shards; ++x) {
          shards_p[data_shards + x] = (uint8_t *) &shards[(parity_shard_offset + x) * blocksize];
        }

        rs_t rs {reed_solomon_new(data_shards, parity_shards)};
        if (!rs || reed_solomon_encode(rs.get(), shards_p.begin(), nr_shards, blocksize) != 0) {
          throw std::runtime_error("Video FEC encoding failed");
        }
      }

      return {
        data_shards,
        nr_shards,
        fecpercentage,
        blocksize,
        prefixsize,
        std::move(shards),
        util::buffer_t<char> {nr_shards * prefixsize},
        std::move(shards_p),
        std::move(payload_buffers),
      };
    }
  }  // namespace fec

  /**
   * @brief Combines two buffers and inserts new buffers at each slice boundary of the result.
   * @param insert_size The number of bytes to insert.
   * @param slice_size The number of bytes between insertions.
   * @param data1 The first data buffer.
   * @param data2 The second data buffer.
   */
  std::vector<uint8_t> concat_and_insert(uint64_t insert_size, uint64_t slice_size, const std::string_view &data1, const std::string_view &data2) {
    auto data_size = data1.size() + data2.size();
    auto pad = data_size % slice_size != 0;
    auto elements = data_size / slice_size + (pad ? 1 : 0);

    std::vector<uint8_t> result;
    result.resize(elements * insert_size + data_size);

    auto next = std::begin(data1);
    auto end = std::end(data1);
    for (auto x = 0; x < elements; ++x) {
      void *p = &result[x * (insert_size + slice_size)];

      // For the last iteration, only copy to the end of the data
      if (x == elements - 1) {
        slice_size = data_size - (x * slice_size);
      }

      // Test if this slice will extend into the next buffer
      if (next + slice_size > end) {
        // Copy the first portion from the first buffer
        auto copy_len = end - next;
        std::copy(next, end, (char *) p + insert_size);

        // Copy the remaining portion from the second buffer
        next = std::begin(data2);
        end = std::end(data2);
        std::copy(next, next + (slice_size - copy_len), (char *) p + copy_len + insert_size);
        next += slice_size - copy_len;
      } else {
        std::copy(next, next + slice_size, (char *) p + insert_size);
        next += slice_size;
      }
    }

    return result;
  }
#endif

  std::vector<uint8_t> replace(const std::string_view &original, const std::string_view &old, const std::string_view &_new) {
    std::vector<uint8_t> replaced;
    replaced.reserve(original.size() + _new.size() - old.size());

    auto begin = std::begin(original);
    auto end = std::end(original);
    auto next = std::search(begin, end, std::begin(old), std::end(old));

    std::copy(begin, next, std::back_inserter(replaced));
    if (next != end) {
      std::copy(std::begin(_new), std::end(_new), std::back_inserter(replaced));
      std::copy(next + old.size(), end, std::back_inserter(replaced));
    }

    return replaced;
  }

  /**
   * @brief Pass gamepad feedback data back to the client.
   * @param session The session object.
   * @param msg The message to pass.
   * @return 0 on success.
   */
  int send_feedback_msg(session_t *session, platf::gamepad_feedback_msg_t &msg) {
    if (!session->control.peer) {
      BOOST_LOG(warning) << "Couldn't send gamepad feedback data, still waiting for PING from Moonlight"sv;
      // Still waiting for PING from Moonlight
      return -1;
    }

    std::string payload;
    if (msg.type == platf::gamepad_feedback_e::rumble) {
      control_rumble_t plaintext;
      plaintext.header.type = packetTypes[IDX_RUMBLE_DATA];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rumble;

      plaintext.useless = 0xC0FFEE;
      plaintext.id = util::endian::little(msg.id);
      plaintext.lowfreq = util::endian::little(data.lowfreq);
      plaintext.highfreq = util::endian::little(data.highfreq);

      BOOST_LOG(verbose) << "Rumble: "sv << msg.id << " :: "sv << util::hex(data.lowfreq).to_string_view() << " :: "sv << util::hex(data.highfreq).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::rumble_triggers) {
      control_rumble_triggers_t plaintext;
      plaintext.header.type = packetTypes[IDX_RUMBLE_TRIGGER_DATA];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rumble_triggers;

      plaintext.id = util::endian::little(msg.id);
      plaintext.left = util::endian::little(data.left_trigger);
      plaintext.right = util::endian::little(data.right_trigger);

      BOOST_LOG(verbose) << "Rumble triggers: "sv << msg.id << " :: "sv << util::hex(data.left_trigger).to_string_view() << " :: "sv << util::hex(data.right_trigger).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_motion_event_state) {
      control_set_motion_event_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_MOTION_EVENT];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.motion_event_state;

      plaintext.id = util::endian::little(msg.id);
      plaintext.reportrate = util::endian::little(data.report_rate);
      plaintext.type = data.motion_type;

      BOOST_LOG(verbose) << "Motion event state: "sv << msg.id << " :: "sv << util::hex(data.report_rate).to_string_view() << " :: "sv << util::hex(data.motion_type).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_rgb_led) {
      control_set_rgb_led_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_RGB_LED];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rgb_led;

      plaintext.id = util::endian::little(msg.id);
      plaintext.r = data.r;
      plaintext.g = data.g;
      plaintext.b = data.b;

      BOOST_LOG(verbose) << "RGB: "sv << msg.id << " :: "sv << util::hex(data.r).to_string_view() << util::hex(data.g).to_string_view() << util::hex(data.b).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_adaptive_triggers) {
      control_adaptive_triggers_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_ADAPTIVE_TRIGGERS];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      plaintext.id = util::endian::little(msg.id);
      plaintext.event_flags = msg.data.adaptive_triggers.event_flags;
      plaintext.type_left = msg.data.adaptive_triggers.type_left;
      std::ranges::copy(msg.data.adaptive_triggers.left, plaintext.left);
      plaintext.type_right = msg.data.adaptive_triggers.type_right;
      std::ranges::copy(msg.data.adaptive_triggers.right, plaintext.right);

      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else {
      BOOST_LOG(error) << "Unknown gamepad feedback message type"sv;
      return -1;
    }

    if (session->broadcast_ref->control_server.send(payload, session->control.peer)) {
      TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session->control.peer->address.address));
      BOOST_LOG(warning) << "Couldn't send gamepad feedback to ["sv << addr << ':' << port << ']';

      return -1;
    }

    return 0;
  }

  int send_hdr_mode(session_t *session, video::hdr_info_t hdr_info) {
    if (!session->control.peer) {
      BOOST_LOG(warning) << "Couldn't send HDR mode, still waiting for PING from Moonlight"sv;
      // Still waiting for PING from Moonlight
      return -1;
    }

    control_hdr_mode_t plaintext {};
    plaintext.header.type = packetTypes[IDX_HDR_MODE];
    plaintext.header.payloadLength = sizeof(control_hdr_mode_t) - sizeof(control_header_v2);

    plaintext.enabled = hdr_info->enabled;
    plaintext.metadata = hdr_info->metadata;

    std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
      encrypted_payload;

    auto payload = encode_control(session, util::view(plaintext), encrypted_payload);
    if (session->broadcast_ref->control_server.send(payload, session->control.peer)) {
      TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session->control.peer->address.address));
      BOOST_LOG(warning) << "Couldn't send HDR mode to ["sv << addr << ':' << port << ']';

      return -1;
    }

    BOOST_LOG(debug) << "Sent HDR mode: " << hdr_info->enabled;
    return 0;
  }

  /**
   * @brief Beam: every few seconds, log what a session sent and what its client reported.
   */
  void log_beam_stats(session_t &session, std::chrono::steady_clock::time_point now) {
    constexpr auto period = 5s;
    auto &stats = session.beam_stats;
    if (session.state.load(std::memory_order_relaxed) != session::state_e::RUNNING) {
      return;
    }
    if (stats.last_log == std::chrono::steady_clock::time_point {}) {
      stats.last_log = now;
      return;
    }
    const auto elapsed = now - stats.last_log;
    if (elapsed < period) {
      return;
    }

    const auto frames = stats.frames.load(std::memory_order_relaxed);
    const auto packets = stats.packets.load(std::memory_order_relaxed);
    const auto bytes = stats.bytes.load(std::memory_order_relaxed);
    const auto key_frames = stats.key_frames.load(std::memory_order_relaxed);
    const auto largest_frame = stats.largest_frame.exchange(0, std::memory_order_relaxed);
    const double seconds = std::chrono::duration<double>(elapsed).count();

    // ENet's estimate for the control channel only; video and audio losses are the client's to see
    std::string control = "no control peer";
    if (session.control.peer) {
      control = std::format(
        "rtt {} ms, control loss {:.1f}%",
        session.control.peer->roundTripTime,
        session.control.peer->packetLoss * 100.0 / ENET_PEER_PACKET_LOSS_SCALE
      );
    }

    BOOST_LOG(info) << std::format(
      "Beam: stream to {}: {:.1f} fps, {:.2f} Mbit/s, {} packets, {} key frames, largest frame {:.1f} KB, {}; configured FEC {}%",
      session.device_name,
      (frames - stats.frames_logged) / seconds,
      (bytes - stats.bytes_logged) * 8 / seconds / 1e6,
      packets - stats.packets_logged,
      key_frames - stats.key_frames_logged,
      largest_frame / 1024.0,
      control,
      config::stream.fec_percentage
    );

    stats.last_log = now;
    stats.frames_logged = frames;
    stats.packets_logged = packets;
    stats.bytes_logged = bytes;
    stats.key_frames_logged = key_frames;
  }

  static void send_termination(control_server_t &server, session_t &session) {
    if (!session.control.peer) return;

    control_terminate_t plaintext;
    plaintext.header.type = packetTypes[IDX_TERMINATION];
    plaintext.header.payloadLength = sizeof(plaintext.ec);
    plaintext.ec = util::endian::big<std::uint32_t>(0x80030023);

    std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
      encrypted_payload;
    auto payload = encode_control(&session, util::view(plaintext), encrypted_payload);
    if (server.send(payload, session.control.peer)) {
      TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session.control.peer->address.address));
      BOOST_LOG(warning) << "Couldn't send termination code to ["sv << addr << ':' << port << ']';
    }
  }

  static void send_pending_control(session_t *session, std::chrono::steady_clock::time_point now) {
    auto &feedback = session->control.feedback_queue;
    while (feedback->peek()) {
      if (auto message = feedback->pop()) send_feedback_msg(session, *message);
    }
    auto &hdr_queue = session->control.hdr_queue;
    while (session->control.peer && hdr_queue->peek()) {
      send_hdr_mode(session, hdr_queue->pop());
    }
    log_beam_stats(*session, now);
  }

  static void control_timeout(session_t &session) {
    auto address = session.control.peer ?
      platf::from_sockaddr((sockaddr *) &session.control.peer->address.address) : session.control.expected_peer_address;
    BOOST_LOG(info) << address << ": Ping Timeout"sv;
    session::stop(session);
  }

  static void execute_control_command(session_t &session, std::uint8_t index) {
    if (!(session.permission & crypto::PERM::server_cmd)) {
      BOOST_LOG(debug) << "Permission Exec Server Cmd denied for ["sv << session.device_name << ']';
      return;
    }
    if (index >= config::sunshine.server_cmds.size()) {
      BOOST_LOG(error) << "Invalid server command index: "sv << static_cast<int>(index);
      return;
    }

    const auto &command = config::sunshine.server_cmds[index];
    BOOST_LOG(info) << "Executing server command: "sv << command.cmd_name;
    std::thread([&command] {
      std::error_code ec;
      auto env = proc::proc.get_env();
      auto working_dir = proc::find_working_directory(command.cmd_val, env);
      auto child = platf::run_command(command.elevated, true, command.cmd_val, working_dir, env, nullptr, ec, nullptr);
      if (ec) {
        BOOST_LOG(error) << "Failed to execute server command: "sv << ec.message();
      } else {
        child.detach();
      }
    }).detach();
  }

#ifdef BEAM_RUST_HOST
  static void control_authentication_failed(session_t &session) {
    BOOST_LOG(error) << "Failed to verify tag"sv;
    session::stop(session);
  }

  static void apply_control_action(void *context, const beam_control_report *report) noexcept {
    using action = beam_control_action;
    auto &session = *static_cast<session_t *>(context);
    const auto &args = report->arguments;
    switch (report->action) {
      case action::ping:
        BOOST_LOG(verbose) << "type [IDX_PERIODIC_PING]"sv;
        break;
      case action::start:
        BOOST_LOG(debug) << "Control stream start message "sv << util::hex(report->wire_type).to_string_view();
        break;
      case action::request_idr:
        BOOST_LOG(debug) << "type [IDX_REQUEST_IDR_FRAME]"sv;
        session.video.idr_events->raise(true);
        break;
      case action::invalidate:
        BOOST_LOG(debug) << "type [IDX_INVALIDATE_REF_FRAMES] first "sv << args[0] << " last "sv << args[1];
        session.video.invalidate_ref_frames_events->raise(std::make_pair(args[0], args[1]));
        break;
      case action::loss_stats:
        BOOST_LOG(verbose) << "type [IDX_LOSS_STATS] count "sv << args[0]
                           << " interval "sv << args[1] << " ms, last good frame "sv << args[2];
        break;
      case action::input:
        if (!input::passthrough(session.input, {report->data, report->length}, session.permission)) {
          session::stop(session);
        }
        break;
      case action::legacy_input:
      case action::legacy_envelope: {
        const bool legacy_input = report->action == action::legacy_input;
        auto &iv = legacy_input ? session.control.legacy_input_enc_iv : session.control.incoming_iv;
        if (!legacy_input) {
          const auto sequence = static_cast<std::uint32_t>(args[0]);
          if (session.config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) {
            iv.resize(12);
            std::memcpy(iv.data(), &sequence, sizeof(sequence));
            iv[10] = 'C';
            iv[11] = 'C';
          } else {
            iv.resize(16);
            iv[0] = static_cast<std::uint8_t>(sequence);
          }
        }
        std::vector<std::uint8_t> plaintext;
        const std::string_view ciphertext {reinterpret_cast<const char *>(report->data), report->length};
        if (session.control.cipher.decrypt(ciphertext, plaintext, &iv)) {
          control_authentication_failed(session);
        } else if (!legacy_input) {
          beam_control_dispatch_legacy_inner(plaintext.data(), plaintext.size(), context, apply_control_action);
        } else {
          if (report->length >= 16 + iv.size()) {
            std::copy_n(report->data + report->length - iv.size(), iv.size(), iv.begin());
          }
          if (beam_control_input_complete(plaintext.data(), plaintext.size()) &&
              !input::passthrough(session.input, plaintext, session.permission)) {
            session::stop(session);
          }
        }
        break;
      }
      case action::server_command:
        execute_control_command(session, static_cast<std::uint8_t>(args[0]));
        break;
      case action::clipboard:
        if (!(session.permission & crypto::PERM::clipboard_set)) {
          BOOST_LOG(debug) << "Permission Clipboard Set denied for ["sv << session.device_name << ']';
        } else {
          BOOST_LOG(info) << "type [IDX_SET_CLIPBOARD] size: "sv << report->length;
        }
        break;
      case action::file_nonce:
        if (!(session.permission & crypto::PERM::file_upload)) {
          BOOST_LOG(debug) << "Permission File Upload denied for ["sv << session.device_name << ']';
        } else {
          BOOST_LOG(info) << "type [IDX_FILE_TRANSFER_NONCE_REQUEST] size: "sv << report->length;
        }
        break;
      case action::unknown:
        BOOST_LOG(debug) << "Control stream unknown type "sv << util::hex(report->wire_type).to_string_view()
                         << " size: "sv << report->length;
        break;
      case action::malformed:
        BOOST_LOG(debug) << "Control: invalid message length"sv;
        break;
      case action::mode_mismatch:
        BOOST_LOG(error) << "Dropping unencrypted message on encrypted control stream: "sv
                         << util::hex(report->wire_type).to_string_view();
        break;
      case action::authentication_failed:
        control_authentication_failed(session);
        break;
      case action::nested_envelope:
        BOOST_LOG(error) << "Bad packet type [IDX_ENCRYPTED] found"sv;
        session::stop(session);
        break;
    }
  }
#endif

  void controlBroadcastThread(control_server_t *server) {
#ifdef BEAM_RUST_HOST
    BOOST_LOG(debug) << "Beam Rust control message dispatcher active"sv;
#else
    server->map(packetTypes[IDX_PERIODIC_PING], [](session_t *session, const std::string_view &payload) {
      BOOST_LOG(verbose) << "type [IDX_PERIODIC_PING]"sv;
    });

    server->map(packetTypes[IDX_START_A], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_START_A]"sv;
    });

    server->map(packetTypes[IDX_START_B], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_START_B]"sv;
    });

    server->map(packetTypes[IDX_LOSS_STATS], [&](session_t *session, const std::string_view &payload) {
      int32_t *stats = (int32_t *) payload.data();
      auto count = stats[0];
      std::chrono::milliseconds t {stats[1]};

      auto lastGoodFrame = stats[3];

      BOOST_LOG(verbose)
        << "type [IDX_LOSS_STATS]"sv << std::endl
        << "---begin stats---" << std::endl
        << "loss count since last report [" << count << ']' << std::endl
        << "time in milli since last report [" << t.count() << ']' << std::endl
        << "last good frame [" << lastGoodFrame << ']' << std::endl
        << "---end stats---";
    });

    server->map(packetTypes[IDX_REQUEST_IDR_FRAME], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_REQUEST_IDR_FRAME]"sv;

      session->video.idr_events->raise(true);
    });

    server->map(packetTypes[IDX_INVALIDATE_REF_FRAMES], [&](session_t *session, const std::string_view &payload) {
      auto frames = (std::int64_t *) payload.data();
      auto firstFrame = frames[0];
      auto lastFrame = frames[1];

      BOOST_LOG(debug)
        << "type [IDX_INVALIDATE_REF_FRAMES]"sv << std::endl
        << "firstFrame [" << firstFrame << ']' << std::endl
        << "lastFrame [" << lastFrame << ']';

      session->video.invalidate_ref_frames_events->raise(std::make_pair(firstFrame, lastFrame));
    });

    server->map(packetTypes[IDX_INPUT_DATA], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_INPUT_DATA]"sv;

      auto tagged_cipher_length = util::endian::big(*(int32_t *) payload.data());
      std::string_view tagged_cipher {payload.data() + sizeof(tagged_cipher_length), (size_t) tagged_cipher_length};

      std::vector<uint8_t> plaintext;

      auto &cipher = session->control.cipher;
      auto &iv = session->control.legacy_input_enc_iv;
      if (cipher.decrypt(tagged_cipher, plaintext, &iv)) {
        // something went wrong :(

        BOOST_LOG(error) << "Failed to verify tag"sv;

        session::stop(*session);
        return;
      }

      if (tagged_cipher_length >= 16 + iv.size()) {
        std::copy(payload.end() - 16, payload.end(), std::begin(iv));
      }

      input::passthrough(session->input, std::move(plaintext), session->permission);
    });

    server->map(packetTypes[IDX_EXEC_SERVER_CMD], [](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_EXEC_SERVER_CMD]"sv;
      if (!payload.empty()) execute_control_command(*session, static_cast<std::uint8_t>(payload.front()));
    });

    server->map(packetTypes[IDX_SET_CLIPBOARD], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(info) << "type [IDX_SET_CLIPBOARD]: "sv << payload << " size: " << payload.size();

      if (!(session->permission & crypto::PERM::clipboard_set)) {
        BOOST_LOG(debug) << "Permission Clipboard Set deined for [" << session->device_name << "]";
        return;
      }
    });

    server->map(packetTypes[IDX_FILE_TRANSFER_NONCE_REQUEST], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(info) << "type [IDX_FILE_TRANSFER_NONCE_REQUEST]: "sv << payload << " size: " << payload.size();

      if (!(session->permission & crypto::PERM::file_upload)) {
        BOOST_LOG(debug) << "Permission File Upload deined for [" << session->device_name << "]";
        return;
      }
    });

    server->map(packetTypes[IDX_ENCRYPTED], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(verbose) << "type [IDX_ENCRYPTED]"sv;

      if (payload.size() < 6) {
        BOOST_LOG(warning) << "Control: Runt packet"sv;
        return;
      }
      auto header = (control_encrypted_p) (payload.data() - 2);

      auto length = util::endian::little(header->length);
      if (length < (16 + 4 + 4) || length != payload.size() - 2) {
        BOOST_LOG(warning) << "Control: Invalid packet length"sv;
        return;
      }

      std::vector<uint8_t> plaintext;
      bool verified;
      {
        auto seq = util::endian::little(header->seq);
        std::string_view tagged_cipher {(char *) header->payload(), static_cast<std::size_t>(length - 4)};
        auto &iv = session->control.incoming_iv;
        if (session->config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) {
          iv.resize(12);
          std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
          iv[10] = 'C';  // Client originated
          iv[11] = 'C';  // Control stream
        } else {
          iv.resize(16);
          iv[0] = (std::uint8_t) seq;
        }
        verified = session->control.cipher.decrypt(tagged_cipher, plaintext, &iv) == 0;
      }

      if (!verified || plaintext.size() < 4) {
        // something went wrong :(

        BOOST_LOG(error) << "Failed to verify tag"sv;

        session::stop(*session);
        return;
      }

      auto type = *(std::uint16_t *) plaintext.data();
      std::string_view next_payload {(char *) plaintext.data() + 4, plaintext.size() - 4};

      if (type == packetTypes[IDX_ENCRYPTED]) {
        BOOST_LOG(error) << "Bad packet type [IDX_ENCRYPTED] found"sv;
        session::stop(*session);
        return;
      }

      // IDX_INPUT_DATA callback will attempt to decrypt unencrypted data, therefore we need pass it directly
      if (type == packetTypes[IDX_INPUT_DATA]) {
        plaintext.erase(std::begin(plaintext), std::begin(plaintext) + 4);
        input::passthrough(session->input, std::move(plaintext), session->permission);
      } else {
        server->call(type, session, next_payload, true);
      }
    });
#endif

    // This thread handles latency-sensitive control messages
    platf::adjust_thread_priority(platf::thread_priority_e::critical);

    // Check for both the full shutdown event and the shutdown event for this
    // broadcast to ensure we can inform connected clients of our graceful
    // termination when we shut down.
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
#ifdef BEAM_RUST_HOST
    struct loop_context {
      control_server_t &server;
      const decltype(shutdown_event) &shutdown;
      const decltype(broadcast_shutdown_event) &broadcast_shutdown;
    } context {*server, shutdown_event, broadcast_shutdown_event};
    const beam_control_callbacks callbacks {
      .stopping = [](void *opaque) noexcept {
        const auto &loop = *static_cast<loop_context *>(opaque);
        return loop.shutdown->peek() || loop.broadcast_shutdown->peek();
      },
      .app_running = [](void *) noexcept {
        if (proc::proc.running() != 0) return true;
        BOOST_LOG(info) << "Process terminated"sv;
        return false;
      },
      .pump = [](void *opaque) noexcept {
        static_cast<loop_context *>(opaque)->server.iterate(150ms);
      },
      .timed_out = [](void *, std::uintptr_t handle) noexcept {
        control_timeout(*reinterpret_cast<session_t *>(handle));
      },
      .phase = [](std::uintptr_t handle) noexcept {
        switch (reinterpret_cast<session_t *>(handle)->state.load(std::memory_order_acquire)) {
          case session::state_e::STOPPING: return beam_control_phase::stopping;
          case session::state_e::STOPPING_GRACEFULLY: return beam_control_phase::graceful;
          default: return beam_control_phase::open;
        }
      },
      .pending = [](void *, std::uintptr_t handle) noexcept {
        send_pending_control(reinterpret_cast<session_t *>(handle), std::chrono::steady_clock::now());
      },
      .finish = [](void *opaque, std::uintptr_t handle, beam_control_phase phase) noexcept {
        auto &control = static_cast<loop_context *>(opaque)->server;
        auto &session = *reinterpret_cast<session_t *>(handle);
        if (phase == beam_control_phase::shutdown) {
          send_termination(control, session);
          session::stop(session);
        } else if (session.control.peer) {
          if (phase == beam_control_phase::graceful) {
            send_termination(control, session);
            enet_peer_disconnect_later(session.control.peer, 0);
            control.flush();
          } else {
            enet_peer_disconnect_now(session.control.peer, 0);
          }
        }
        session.controlEnd.raise(true);
      },
    };
    BOOST_LOG(debug) << "Beam Rust control session registry active"sv;
    beam_control_hub_run(server->sessions.get(), &context, &callbacks);
#else
    while (!shutdown_event->peek() && !broadcast_shutdown_event->peek()) {
      bool has_session_awaiting_peer = false;

      {
        auto lg = server->_sessions.lock();

        auto now = std::chrono::steady_clock::now();

        KITTY_WHILE_LOOP(auto pos = std::begin(*server->_sessions), pos != std::end(*server->_sessions), {
          // Don't perform additional session processing if we're shutting down
          if (shutdown_event->peek() || broadcast_shutdown_event->peek()) {
            break;
          }

          auto session = *pos;

          if (now > session->pingTimeout) control_timeout(*session);

          const auto phase = session->state.load(std::memory_order_acquire);
          if (phase == session::state_e::STOPPING || phase == session::state_e::STOPPING_GRACEFULLY) {
            pos = server->_sessions->erase(pos);

            if (session->control.peer) {
              {
                auto ptslg = server->_peer_to_session.lock();
                server->_peer_to_session->erase(session->control.peer);
              }

              if (phase == session::state_e::STOPPING_GRACEFULLY) {
                send_termination(*server, *session);
                // Let the reliable termination message go out before disconnecting.
                enet_peer_disconnect_later(session->control.peer, 0);
                server->flush();
              } else {
                enet_peer_disconnect_now(session->control.peer, 0);
              }
            }

            session->controlEnd.raise(true);
            continue;
          }

          // Remember if we have a session that's waiting for a peer to connect to the
          // control stream. This ensures the clients are properly notified even when
          // the app terminates before they finish connecting.
          if (!session->control.peer) {
            has_session_awaiting_peer = true;
          } else {
            send_pending_control(session, now);
          }

          ++pos;
        })
      }

      // Don't break until any pending sessions either expire or connect
      if (proc::proc.running() == 0 && !has_session_awaiting_peer) {
        BOOST_LOG(info) << "Process terminated"sv;
        break;
      }

      server->iterate(150ms);
    }

    // Let all remaining connections know the server is shutting down.
    auto lg = server->_sessions.lock();
    server->accepting_sessions = false;
    for (auto *session : *server->_sessions) {
      send_termination(*server, *session);
      session::stop(*session);
      session->controlEnd.raise(true);
    }
#endif

    server->flush();
  }

#ifndef BEAM_RUST_HOST
  void recvThread(broadcast_ctx_t &ctx) {
    auto shutdown = mail::man->event<bool>(mail::broadcast_shutdown);
    auto listen = [&](udp::socket &sock, ping_routes_t &routes, broadcast_ctx_t::receive_t &receive) {
      receive.completed = [shutdown, &sock, &routes, &receive](const boost::system::error_code &ec, size_t bytes) {
        if (shutdown->peek()) return;
        if (!ec) {
          routes.receive(receive.peer, {receive.buffer.data(), bytes});
        } else if (ec != boost::system::errc::connection_refused && ec != boost::system::errc::connection_reset) {
          BOOST_LOG(error) << "Couldn't receive data from udp socket: "sv << ec.message();
        }
        sock.async_receive_from(asio::buffer(receive.buffer), receive.peer, receive.completed);
      };
      sock.async_receive_from(asio::buffer(receive.buffer), receive.peer, receive.completed);
    };

    listen(ctx.video_sock, ctx.video_pings, ctx.video_receive);
    listen(ctx.audio_sock, ctx.audio_pings, ctx.audio_receive);
    ctx.io_context.run();
  }
#endif

#ifdef BEAM_RUST_HOST
  void videoBroadcastThread(std::uintptr_t socket, beam::media_queue &packets) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
#else
  void videoBroadcastThread(udp::socket &sock) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    auto packets = mail::man->queue<video::packet_t>(mail::video_packets);
    const auto video_epoch = std::chrono::steady_clock::now();
#endif

    // Video traffic is sent on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    logging::min_max_avg_periodic_logger<double> frame_processing_latency_logger(debug, "Frame processing latency", "ms");

#ifdef BEAM_RUST_HOST
    logging::min_max_avg_periodic_logger<double> frame_send_max_logger(debug, "Network: longest send per frame", "ms");
    logging::min_max_avg_periodic_logger<double> frame_fec_max_logger(debug, "Network: longest FEC block per frame", "ms");
#else
    logging::time_delta_periodic_logger frame_send_batch_latency_logger(debug, "Network: each send_batch() latency");
    logging::time_delta_periodic_logger frame_fec_latency_logger(debug, "Network: each FEC block latency");
#endif
    logging::time_delta_periodic_logger frame_network_latency_logger(debug, "Network: frame's overall network latency");

#ifdef BEAM_RUST_HOST
    std::unique_ptr<void, decltype(&beam_video_sender_free)> sender {beam_video_sender_create(), beam_video_sender_free};
    const auto video_epoch = std::chrono::steady_clock::now();
    BOOST_LOG(debug) << "Beam Rust video pacing active"sv;
    BOOST_LOG(debug) << "Beam Rust video frame sender active"sv;
#else
    crypto::aes_t iv(12);

    auto timer = platf::create_high_precision_timer();
    if (!timer || !*timer) {
      BOOST_LOG(error) << "Failed to create timer, aborting video broadcast thread";
      return;
    }

    auto ratecontrol_next_frame_start = std::chrono::steady_clock::now();
#endif

#ifdef BEAM_RUST_HOST
    while (auto entry = packets.pop()) {
      auto *packet = static_cast<video::packet_raw_t *>(entry.data());
      auto *session = static_cast<session_t *>(entry.owner());
#else
    while (auto packet = packets->pop()) {
      auto *session = static_cast<session_t *>(packet->channel_data);
#endif
      if (shutdown_event->peek()) {
        break;
      }

#ifdef BEAM_RUST_HOST
      const auto sequence = packet->frame_index();
      const auto previous = std::exchange(session->video.last_dequeued_frame, sequence);
      if (previous && sequence > *previous + 1) {
        if (const auto &network = session->config.monitor.beam_network) {
          network->stale_video_frames.fetch_add(sequence - *previous - 1, std::memory_order_relaxed);
        }
        session->video.awaiting_keyframe |= !packet->is_idr();
      }
      if (session->video.awaiting_keyframe && !packet->is_idr()) {
        const auto now = std::chrono::steady_clock::now();
        if (now - session->video.last_queue_refresh >= 250ms) {
          session->video.last_queue_refresh = now;
          session->video.idr_events->raise(true);
        }
        if (const auto &network = session->config.monitor.beam_network) {
          network->stale_video_frames.fetch_add(1, std::memory_order_relaxed);
        }
        continue;
      }
      session->video.awaiting_keyframe = false;
#endif

      frame_network_latency_logger.first_point_now();

      auto source_address = session->source_address();

      std::string_view payload {(char *) packet->data(), packet->data_size()};
      std::vector<uint8_t> payload_with_replacements;

      // Apply replacements on the packet payload before performing any other operations.
      // We need to know the final frame size to calculate the last packet size, and we
      // must avoid matching replacements against the frame header or any other non-video
      // part of the payload.
      if (packet->is_idr() && packet->replacements) {
        for (const auto &replacement : *packet->replacements) {
          const std::string_view frame_old {reinterpret_cast<const char *>(replacement.old.begin()), replacement.old.size()};
          const std::string_view frame_new {reinterpret_cast<const char *>(replacement.replacement.begin()), replacement.replacement.size()};

          payload_with_replacements = replace(payload, frame_old, frame_new);
          payload = {(char *) payload_with_replacements.data(), payload_with_replacements.size()};
        }
      }

      const std::uint8_t frame_type = packet->is_idr() ? 2 : packet->after_ref_frame_invalidation ? 5 : 1;
      std::uint16_t latency = 0;
      if (packet->frame_timestamp) {
        auto duration_to_latency = [](const std::chrono::steady_clock::duration &duration) {
          const auto duration_us = std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
          return (uint16_t) std::clamp<decltype(duration_us)>((duration_us + 50) / 100, 0, std::numeric_limits<uint16_t>::max());
        };

        latency = duration_to_latency(std::chrono::steady_clock::now() - *packet->frame_timestamp);
        frame_processing_latency_logger.collect_and_log(latency / 10.);
      }

      auto record_frame = [&](std::size_t packed_size) {
        session->beam_stats.frames.fetch_add(1, std::memory_order_relaxed);
        session->beam_stats.bytes.fetch_add(packed_size, std::memory_order_relaxed);
        if (packet->is_idr()) {
          session->beam_stats.key_frames.fetch_add(1, std::memory_order_relaxed);
        }
        for (auto largest = session->beam_stats.largest_frame.load(std::memory_order_relaxed);
             packed_size > largest && !session->beam_stats.largest_frame.compare_exchange_weak(largest, packed_size, std::memory_order_relaxed);) {
        }
      };

      auto blocksize = session->config.packetsize + MAX_RTP_HEADER_SIZE;
      const auto min_parity = std::max(session->config.minRequiredFecPackets, 0);
#ifdef BEAM_RUST_HOST
      const bool measure = frame_send_max_logger.is_enabled();
      const auto &network = session->config.monitor.beam_network;
      const auto budget = network ? network->budget_kbps.load(std::memory_order_relaxed) : 0;
      // The sender is shared, so avoid an extra wait when another session is active.
      const bool pace = config::stream.network_packet_pacing && budget > 0 && budget <= 6000 &&
                        rtsp_stream::session_count_snapshot() <= 1;
      using rtp_tick = std::chrono::duration<uint32_t, std::ratio<1, 90000>>;
      const auto timestamp = packet->frame_timestamp ?
        std::chrono::round<rtp_tick>(*packet->frame_timestamp - video_epoch).count() : 0;
      const beam::video_frame_spec spec {
        static_cast<std::uint32_t>(packet->frame_index()),
        session->video.lowseq,
        timestamp,
        static_cast<std::uint32_t>(blocksize),
        static_cast<std::uint32_t>(network ? network->fec_percent.load(std::memory_order_relaxed) : config::stream.fec_percentage),
        static_cast<std::uint32_t>(min_parity),
        pace ? static_cast<std::uint32_t>(budget) : 0u,
        static_cast<std::uint32_t>(std::max(0, session->config.monitor.framerate)),
        latency,
        frame_type,
        packet->frame_timestamp.has_value(),
        measure,
      };
      const auto report = platf::send_video_frame(sender.get(), session->video.cipher.get(),
        socket, session->video.peer.address(),
        session->video.peer.port(), source_address, payload, spec);
      if (report.bytes != 0) {
        record_frame(report.bytes);
        BOOST_LOG(verbose) << "Generating "sv << report.blocks << " FEC blocks"sv;
        if (report.requested_blocks > report.blocks) {
          BOOST_LOG(warning) << "Skipping FEC for abnormally large encoded frame (needed "sv << report.requested_blocks << " FEC blocks)"sv;
        }
      }
      session->video.lowseq += report.packets;
      session->beam_stats.packets.fetch_add(report.packets, std::memory_order_relaxed);
      if (report.timer_error != 0) {
        BOOST_LOG(warning) << "Video pacing timer failed: "sv << report.timer_error;
      }
      if (report.socket_error != 0) {
        BOOST_LOG(warning) << "WSASendMsg() failed: "sv << report.socket_error << " ("sv << report.failed_packets << " packets)"sv;
      }
      if (report.status == beam::video_send_status::packetization_failed) {
        BOOST_LOG(error) << "Cannot packetize encoded video frame ("sv << payload.size() << " bytes)"sv;
        continue;
      }
      if (report.status == beam::video_send_status::encryption_failed) {
        BOOST_LOG(error) << "Video packet encryption failed; ending the session"sv;
        session::stop(*session);
        continue;
      }
      if (measure) {
        frame_fec_max_logger.collect_and_log(static_cast<double>(report.fec_max_ns) / 1000000.);
        frame_send_max_logger.collect_and_log(static_cast<double>(report.send_max_ns) / 1000000.);
      }
      frame_network_latency_logger.second_point_now_and_log();
      BOOST_LOG(verbose) << "Sent Frame seq ["sv << packet->frame_index() << "] pts ["sv << report.timestamp
                         << "] shards ["sv << report.packets << "/"sv << report.last_fec_percentage << "%]"sv
                         << (!packet->frame_timestamp ? " Dupe" : "")
                         << (packet->is_idr() ? " Key" : "")
                         << (packet->after_ref_frame_invalidation ? " RFI" : "");
#ifdef _WIN32
      if (!session->video.tuning_frame_sent && report.packets > report.failed_packets) {
        session->video.tuning_frame_sent = true;
        platf::stream_tuning_frame_sent();
      }
#endif
#else
      const auto &active_network = session->config.monitor.beam_network;
      auto fecPercentage = active_network ? active_network->fec_percent.load(std::memory_order_relaxed) : config::stream.fec_percentage;
      auto payload_blocksize = blocksize - sizeof(video_packet_raw_t);
      video_short_frame_header_t frame_header = {};
      frame_header.headerType = 0x01;
      frame_header.frameType = frame_type;
      frame_header.frame_processing_latency = latency;
      const auto last_payload = (payload.size() + sizeof(frame_header)) % payload_blocksize;
      frame_header.lastPayloadLen = last_payload ? last_payload : payload_blocksize;
      auto payload_new = concat_and_insert(sizeof(video_packet_raw_t), payload_blocksize, std::string_view {(char *) &frame_header, sizeof(frame_header)}, payload);
      payload = std::string_view {(char *) payload_new.data(), payload_new.size()};
      const auto packed_size = payload.size();

      // There are 2 bits for FEC block count for a maximum of 4 FEC blocks
      constexpr auto MAX_FEC_BLOCKS = 4;

      // The max number of data shards per block is found by solving this system of equations for D:
      // D = 255 - P
      // P = D * F
      // which results in the solution:
      // D = 255 / (1 + F)
      // multiplied by 100 since F is the percentage as an integer:
      // D = (255 * 100) / (100 + F)
      auto max_data_shards_per_fec_block = (DATA_SHARDS_MAX * 100) / (100 + fecPercentage);

      // Compute the number of FEC blocks needed for this frame using the block size and max shards
      auto max_data_per_fec_block = max_data_shards_per_fec_block * blocksize;
      auto fec_blocks_needed = (payload.size() + (max_data_per_fec_block - 1)) / max_data_per_fec_block;

      // If the number of FEC blocks needed exceeds the protocol limit, turn off FEC for this frame.
      // For normal FEC percentages, this should only happen for enormous frames (over 800 packets at 20%).
      if (fec_blocks_needed > MAX_FEC_BLOCKS) {
        BOOST_LOG(warning) << "Skipping FEC for abnormally large encoded frame (needed "sv << fec_blocks_needed << " FEC blocks)"sv;
        fecPercentage = 0;
        fec_blocks_needed = MAX_FEC_BLOCKS;
      }

      std::array<std::string_view, MAX_FEC_BLOCKS> fec_blocks;

      // Align individual FEC blocks to blocksize
      auto unaligned_size = payload.size() / fec_blocks_needed;
      auto aligned_size = ((unaligned_size + (blocksize - 1)) / blocksize) * blocksize;

      // If we exceed the 10-bit FEC packet index (which means our frame exceeded 4096 packets),
      // the frame will be unrecoverable. Log an error for this case.
      if (aligned_size / blocksize >= 1024) {
        BOOST_LOG(error) << "Encoder produced a frame too large to send! Is the encoder broken? (needed "sv << (aligned_size / blocksize) << " packets)"sv;
      }

      // Split the data into aligned FEC blocks
      for (int x = 0; x < fec_blocks_needed; ++x) {
        if (x == fec_blocks_needed - 1) {
          // The last block must extend to the end of the payload
          fec_blocks[x] = payload.substr(x * aligned_size);
        } else {
          // Earlier blocks just extend to the next block offset
          fec_blocks[x] = payload.substr(x * aligned_size, aligned_size);
        }
      }

      BOOST_LOG(verbose) << "Generating "sv << fec_blocks_needed << " FEC blocks"sv;

      record_frame(packed_size);

      auto lowseq = session->video.lowseq;
      try {
        // Send less than 64K in a single batch.
        // On Windows, batches above 64K seem to bypass SO_SNDBUF regardless of its size,
        // appear in "Other I/O" and begin waiting for interrupts.
        // This gives inconsistent performance so we'd rather avoid it.
        size_t send_batch_size = 64 * 1024 / blocksize;
        // Also don't exceed 64 packets, which can happen when Moonlight requests
        // unusually small packet size.
        // Generic Segmentation Offload on Linux can't do more than 64.
        send_batch_size = std::clamp<size_t>(send_batch_size, 1, 64);

        // Don't ignore the last ratecontrol group of the previous frame
        // Use around 80% of 1 Gbit/s.
        const auto ratecontrol_packets_in_1ms = std::max<std::size_t>(1, std::giga::num * 80 / 100 / 1000 / blocksize / 8);
        auto ratecontrol_frame_start = std::max(ratecontrol_next_frame_start, std::chrono::steady_clock::now());

        size_t ratecontrol_frame_packets_sent = 0;
        size_t ratecontrol_group_packets_sent = 0;

        // RTP video timestamps use a 90 KHz clock and the frame timestamp from
        // capture, or the pacing clock for a repeated frame.
        const bool frame_is_dupe = !packet->frame_timestamp;
        const auto frame_time = packet->frame_timestamp.value_or(ratecontrol_next_frame_start);
        using rtp_tick = std::chrono::duration<uint32_t, std::ratio<1, 90000>>;
        const auto timestamp = std::chrono::round<rtp_tick>(frame_time - video_epoch).count();

        const auto send_block = [&](std::size_t blockIndex) {
          const auto current_payload = fec_blocks[blockIndex];
          auto packets = (current_payload.size() + (blocksize - 1)) / blocksize;

          for (int x = 0; x < packets; ++x) {
            auto *inspect = (video_packet_raw_t *) &current_payload[x * blocksize];

            inspect->packet.frameIndex = packet->frame_index();
            inspect->packet.streamPacketIndex = ((uint32_t) lowseq + x) << 8;

            // Match multiFecFlags with Moonlight
            inspect->packet.multiFecFlags = 0x10;
            inspect->packet.multiFecBlocks = (blockIndex << 4) | ((fec_blocks_needed - 1) << 6);

            inspect->packet.flags = FLAG_CONTAINS_PIC_DATA;
            if (x == 0) {
              inspect->packet.flags |= FLAG_SOF;
            }
            if (x == packets - 1) {
              inspect->packet.flags |= FLAG_EOF;
            }
          }
          frame_fec_latency_logger.first_point_now();
          auto shards = fec::encode(current_payload, blocksize, fecPercentage, min_parity,
            session->video.cipher ? sizeof(video_packet_enc_prefix_t) : 0);
          frame_fec_latency_logger.second_point_now_and_log();
          const auto *headers = shards.prefix(0);
          const auto prefix_size = shards.prefixsize;
          const auto shard_count = shards.size();
          auto &payload_buffers = shards.payload_buffers;

          auto peer_address = session->video.peer.address();
          auto batch_info = platf::batched_send_info_t {
            headers,
            prefix_size,
            payload_buffers,
            static_cast<size_t>(blocksize),
            0,
            0,
            (uintptr_t) sock.native_handle(),
            peer_address,
            session->video.peer.port(),
            source_address,
          };

          for (size_t next_shard_to_send = 0; next_shard_to_send < shard_count;) {
            const auto current_batch_size = std::min(send_batch_size, shard_count - next_shard_to_send);
            for (auto x = next_shard_to_send; x < next_shard_to_send + current_batch_size; ++x) {
              auto *inspect = (video_packet_raw_t *) shards.data(x);
              inspect->packet.fecInfo =
                (x << 12 |
                 shards.data_shards << 22 |
                 shards.percentage << 4);

              inspect->rtp.header = 0x80 | FLAG_EXTENSION;
              inspect->rtp.sequenceNumber = util::endian::big<uint16_t>(lowseq + x);
              inspect->rtp.timestamp = util::endian::big<uint32_t>(timestamp);

              inspect->packet.multiFecBlocks = (blockIndex << 4) | ((fec_blocks_needed - 1) << 6);
              inspect->packet.frameIndex = packet->frame_index();

              if (session->video.cipher) {
                // Each launch supplies a fresh key. Use the packet counter as
                // the invocation field and 'V' as the video domain byte.
                if (session->video.gcm_iv_counter == std::numeric_limits<std::uint64_t>::max()) {
                  return false;
                }
                std::copy_n((uint8_t *) &session->video.gcm_iv_counter, sizeof(session->video.gcm_iv_counter), std::begin(iv));
                iv[11] = 'V';
                session->video.gcm_iv_counter++;

                auto *prefix = (video_packet_enc_prefix_t *) shards.prefix(x);
                prefix->frameNumber = packet->frame_index();
                std::copy(std::begin(iv), std::end(iv), prefix->iv);
                if (session->video.cipher->encrypt(std::string_view {(char *) inspect, (size_t) blocksize},
                      prefix->tag, (uint8_t *) inspect, &iv) != blocksize) {
                  return false;
                }
              }
            }

            // Pace within the frame and account for the last batch of the previous frame.
            if (ratecontrol_group_packets_sent >= ratecontrol_packets_in_1ms ||
                ratecontrol_frame_packets_sent == 0) {
              auto due = ratecontrol_frame_start +
                         std::chrono::duration_cast<std::chrono::nanoseconds>(1ms) *
                           ratecontrol_frame_packets_sent / ratecontrol_packets_in_1ms;

              auto now = std::chrono::steady_clock::now();
              if (now < due) {
                timer->sleep_for(due - now);
              }

              ratecontrol_group_packets_sent = 0;
            }

            batch_info.block_offset = next_shard_to_send;
            batch_info.block_count = current_batch_size;

            frame_send_batch_latency_logger.first_point_now();
            if (!platf::send_batch(batch_info)) {
              BOOST_LOG(verbose) << "Falling back to unbatched send"sv;
              for (auto y = 0; y < current_batch_size; y++) {
                const auto index = next_shard_to_send + y;
                const auto *data = shards.data(index);
                auto send_info = platf::send_info_t {
                  headers ? headers + index * prefix_size : nullptr,
                  prefix_size,
                  data,
                  static_cast<size_t>(blocksize),
                  (uintptr_t) sock.native_handle(),
                  peer_address,
                  session->video.peer.port(),
                  source_address,
                };

                platf::send(send_info);
              }
            }
            frame_send_batch_latency_logger.second_point_now_and_log();

            ratecontrol_group_packets_sent += current_batch_size;
            ratecontrol_frame_packets_sent += current_batch_size;
            session->beam_stats.packets.fetch_add(current_batch_size, std::memory_order_relaxed);
            next_shard_to_send += current_batch_size;
          }

          // remember this in case the next frame comes immediately
          ratecontrol_next_frame_start = ratecontrol_frame_start +
                                         std::chrono::duration_cast<std::chrono::nanoseconds>(1ms) *
                                           ratecontrol_frame_packets_sent / ratecontrol_packets_in_1ms;

          frame_network_latency_logger.second_point_now_and_log();

          BOOST_LOG(verbose) << "Sent Frame seq ["sv << packet->frame_index() << "] pts ["sv << timestamp
                             << "] shards ["sv << shard_count << "/"sv << shards.percentage << "%]"sv
                             << (frame_is_dupe && blockIndex == 0 ? " Dupe" : "")
                             << (packet->is_idr() ? " Key" : "")
                             << (packet->after_ref_frame_invalidation ? " RFI" : "");

          lowseq += shard_count;
          return true;
        };

        std::size_t block = 0;
        for (; block < fec_blocks_needed; ++block) {
          if (!send_block(block)) {
            break;
          }
        }
        if (block != fec_blocks_needed) {
          BOOST_LOG(error) << "Video packet encryption failed; ending the session"sv;
          session::stop(*session);
          continue;
        }

        session->video.lowseq = lowseq;
      } catch (const std::exception &e) {
        BOOST_LOG(error) << "Broadcast video failed "sv << e.what();
        std::this_thread::sleep_for(100ms);
      }
#endif
    }

    shutdown_event->raise(true);
  }

#ifdef BEAM_RUST_HOST
  void audioBroadcastThread(std::uintptr_t socket, beam::media_queue &packets) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
#else
  void audioBroadcastThread(udp::socket &sock) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    auto packets = mail::man->queue<audio::packet_t>(mail::audio_packets);

    audio_packet_t audio_packet;
    fec::rs_t rs {reed_solomon_new(RTPA_DATA_SHARDS, RTPA_FEC_SHARDS)};

    // For unknown reasons, the RS parity matrix computed by our RS implementation
    // doesn't match the one Nvidia uses for audio data. I'm not exactly sure why,
    // but we can simply replace it with the matrix generated by OpenFEC which
    // works correctly. This is possible because the data and FEC shard count is
    // constant and known in advance.
    const unsigned char parity[] = {0x77, 0x40, 0x38, 0x0e, 0xc7, 0xa7, 0x0d, 0x6c};
    memcpy(rs.get()->p, parity, sizeof(parity));
    crypto::aes_t iv(16);

    audio_packet.rtp.header = 0x80;
    audio_packet.rtp.packetType = 97;
    audio_packet.rtp.ssrc = 0;
#endif

    // Audio traffic is sent on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

#ifdef BEAM_RUST_HOST
    while (auto entry = packets.pop()) {
      auto *session = static_cast<session_t *>(entry.owner());
      const auto *data = static_cast<const std::uint8_t *>(entry.data());
#else
    while (auto packet = packets->pop()) {
      TUPLE_2D_REF(channel_data, packet_data, *packet);
      auto *session = static_cast<session_t *>(channel_data);
#endif
      if (shutdown_event->peek()) {
        break;
      }

      auto source_address = session->source_address();

#ifdef BEAM_RUST_HOST
      struct audio_send_context {
        std::uintptr_t socket;
        boost::asio::ip::address peer_address;
        boost::asio::ip::address &local_address;
        std::uint16_t port;
        bool failed;
      } context {socket, session->audio.peer.address(),
        source_address, session->audio.peer.port(), false};
      const auto emit = [](void *opaque, const char *header, std::size_t header_size,
                          const char *payload, std::size_t payload_size) noexcept {
        auto &target = *static_cast<audio_send_context *>(opaque);
        if (target.failed) return;
        try {
          auto info = platf::send_info_t {header, header_size, payload, payload_size,
            target.socket, target.peer_address, target.port, target.local_address};
          platf::send(info);
        } catch (...) {
          target.failed = true;
        }
      };
      if (!beam_audio_packetize(session->audio.packets.get(), data, entry.size(), emit, &context)) {
        BOOST_LOG(error) << "Couldn't encode audio packet; ending the session"sv;
        session::stop(*session);
      }
      if (context.failed) BOOST_LOG(error) << "Broadcast audio failed"sv;
#else
      auto sequenceNumber = session->audio.sequenceNumber;
      auto timestamp = session->audio.timestamp;

      auto &shards_p = session->audio.shards_p;
      auto *destination = shards_p[sequenceNumber % RTPA_DATA_SHARDS];
      *(std::uint32_t *) iv.data() = util::endian::big<std::uint32_t>(session->audio.avRiKeyId + sequenceNumber);
      auto bytes = encode_audio(session->config.encryptionFlagsEnabled & SS_ENC_AUDIO, packet_data, destination, iv, session->audio.cipher);
      if (bytes < 0) {
        BOOST_LOG(error) << "Couldn't encode audio packet"sv;
        break;
      }

      BOOST_LOG(verbose) << "Audio [seq "sv << sequenceNumber << ", pts "sv << timestamp << "] ::  send..."sv;

      audio_packet.rtp.sequenceNumber = util::endian::big(sequenceNumber);
      audio_packet.rtp.timestamp = util::endian::big(timestamp);

      session->audio.sequenceNumber++;
      session->audio.timestamp += session->config.audio.packetDuration;

      auto peer_address = session->audio.peer.address();
      try {
        auto send_info = platf::send_info_t {
          (const char *) &audio_packet,
          sizeof(audio_packet),
          (const char *) destination,
          (size_t) bytes,
          (uintptr_t) sock.native_handle(),
          peer_address,
          session->audio.peer.port(),
          source_address,
        };
        platf::send(send_info);

        auto &fec_packet = session->audio.fec_packet;
        // initialize the FEC header at the beginning of the FEC block
        if (sequenceNumber % RTPA_DATA_SHARDS == 0) {
          fec_packet.fecHeader.baseSequenceNumber = util::endian::big(sequenceNumber);
          fec_packet.fecHeader.baseTimestamp = util::endian::big(timestamp);
        }

        // generate parity shards at the end of the FEC block
        if ((sequenceNumber + 1) % RTPA_DATA_SHARDS == 0) {
          reed_solomon_encode(rs.get(), shards_p.begin(), RTPA_TOTAL_SHARDS, bytes);

          for (auto x = 0; x < RTPA_FEC_SHARDS; ++x) {
            fec_packet.rtp.sequenceNumber = util::endian::big<std::uint16_t>(sequenceNumber + x + 1);
            fec_packet.fecHeader.fecShardIndex = x;

            auto send_info = platf::send_info_t {
              (const char *) &fec_packet,
              sizeof(fec_packet),
              (const char *) shards_p[RTPA_DATA_SHARDS + x],
              (size_t) bytes,
              (uintptr_t) sock.native_handle(),
              peer_address,
              session->audio.peer.port(),
              source_address,
            };
            platf::send(send_info);
            BOOST_LOG(verbose) << "Audio FEC ["sv << (sequenceNumber & ~(RTPA_DATA_SHARDS - 1)) << ' ' << x << "] ::  send..."sv;
          }
        }
      } catch (const std::exception &e) {
        BOOST_LOG(error) << "Broadcast audio failed "sv << e.what();
        std::this_thread::sleep_for(100ms);
      }
#endif
    }

    shutdown_event->raise(true);
  }

  int start_broadcast(broadcast_ctx_t &ctx) {
    auto address_family = net::af_from_enum_string(config::sunshine.address_family);
    auto control_port = net::map_port(CONTROL_PORT);
    auto video_port = net::map_port(VIDEO_STREAM_PORT);
    auto audio_port = net::map_port(AUDIO_STREAM_PORT);

    if (ctx.control_server.bind(address_family, control_port)) {
      BOOST_LOG(error) << "Couldn't bind Control server to port ["sv << control_port << "], likely another process already bound to the port"sv;

      return -1;
    }

#ifdef BEAM_RUST_HOST
    const auto log = [](beam_media_io_operation operation, std::int32_t error_code) noexcept {
      constexpr std::array messages {
        "Could not open video UDP socket"sv, "Could not open audio UDP socket"sv,
        "Media receiver failed"sv, "Video receive failed"sv, "Audio receive failed"sv,
        "Could not set video UDP send buffer"sv,
      };
      BOOST_LOG(error) << messages[static_cast<std::size_t>(operation)] << " ("sv << error_code << ')';
    };
    if (!ctx.media.open(address_family != net::IPV4, video_port, audio_port, log)) return -1;

    try {
      ctx.video_thread = std::thread {videoBroadcastThread, ctx.media.socket(true), std::ref(ctx.video_packets)};
      ctx.audio_thread = std::thread {audioBroadcastThread, ctx.media.socket(false), std::ref(ctx.audio_packets)};
      ctx.control_thread = std::thread {controlBroadcastThread, &ctx.control_server};
    } catch (const std::system_error &ex) {
      BOOST_LOG(error) << "Could not start media broadcast: "sv << ex.what();
      end_broadcast(ctx);
      return -1;
    }
    BOOST_LOG(debug) << "Beam Rust media queues active"sv;
    BOOST_LOG(info) << "Beam Rust media handshake active"sv;
    BOOST_LOG(debug) << "Beam Rust media UDP sockets active"sv;
#else
    auto protocol = address_family == net::IPV4 ? udp::v4() : udp::v6();
    boost::system::error_code ec;
    ctx.video_sock.open(protocol, ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't open socket for Video server: "sv << ec.message();

      return -1;
    }

    // Set video socket send buffer size (SO_SENDBUF) to 1MB
    try {
      ctx.video_sock.set_option(boost::asio::socket_base::send_buffer_size(1024 * 1024));
    } catch (...) {
      BOOST_LOG(error) << "Failed to set video socket send buffer size (SO_SENDBUF)";
    }

    ctx.video_sock.bind(udp::endpoint(protocol, video_port), ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't bind Video server to port ["sv << video_port << "]: "sv << ec.message();

      return -1;
    }

    ctx.audio_sock.open(protocol, ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't open socket for Audio server: "sv << ec.message();

      return -1;
    }

    ctx.audio_sock.bind(udp::endpoint(protocol, audio_port), ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't bind Audio server to port ["sv << audio_port << "]: "sv << ec.message();

      return -1;
    }

    ctx.video_thread = std::thread {videoBroadcastThread, std::ref(ctx.video_sock)};
    ctx.audio_thread = std::thread {audioBroadcastThread, std::ref(ctx.audio_sock)};
    ctx.control_thread = std::thread {controlBroadcastThread, &ctx.control_server};
    ctx.recv_thread = std::thread {recvThread, std::ref(ctx)};
#endif

    return 0;
  }

  void end_broadcast(broadcast_ctx_t &ctx) {
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

    broadcast_shutdown_event->raise(true);

#ifdef BEAM_RUST_HOST
    ctx.video_packets.stop();
    ctx.audio_packets.stop();
    ctx.media.stop();
#else
    auto video_packets = mail::man->queue<video::packet_t>(mail::video_packets);
    auto audio_packets = mail::man->queue<audio::packet_t>(mail::audio_packets);
    video_packets->stop();
    audio_packets->stop();
    ctx.io_context.stop();
    video_packets.reset();
    audio_packets.reset();
    BOOST_LOG(debug) << "Waiting for main listening thread to end..."sv;
    ctx.recv_thread.join();
    ctx.video_sock.close();
    ctx.audio_sock.close();
#endif
    BOOST_LOG(debug) << "Waiting for main video thread to end..."sv;
    if (ctx.video_thread.joinable()) ctx.video_thread.join();
    BOOST_LOG(debug) << "Waiting for main audio thread to end..."sv;
    if (ctx.audio_thread.joinable()) ctx.audio_thread.join();
    BOOST_LOG(debug) << "Waiting for main control thread to end..."sv;
    if (ctx.control_thread.joinable()) ctx.control_thread.join();
    BOOST_LOG(debug) << "All broadcasting threads ended"sv;

    broadcast_shutdown_event->reset();
  }

  bool recv_ping(session_t &session,
#ifdef BEAM_RUST_HOST
                 bool video,
#else
                 ping_routes_t &routes,
#endif
                 beam::streaming::media_handshake &handshake,
                 udp::endpoint &peer, std::string_view track) {
    using result_t = beam::streaming::media_handshake_result;
    const auto result = handshake.wait(peer, config::stream.ping_timeout);
#ifdef BEAM_RUST_HOST
    session.broadcast_ref->media.remove(video, handshake);
#else
    routes.remove(session.ping_payload, session.legacy_ping_address, handshake);
#endif
    if (result == result_t::timed_out) {
      BOOST_LOG(error) << "Initial Ping Timeout ("sv << track << ')';
    }
    return result == result_t::received && stream::session::state(session) == stream::session::state_e::RUNNING;
  }

  void videoThread(session_t *session) {
    session->state.wait(session::state_e::STARTING, std::memory_order_acquire);
    if (session::state(*session) == session::state_e::STOPPED) return;
    auto fg = util::fail_guard([&]() {
      session::stop(*session);
    });

    auto &ref = session->broadcast_ref;
#ifdef BEAM_RUST_HOST
    constexpr bool video = true;
    const auto socket = ref->media.socket(video);
#else
    auto &video = ref->video_pings;
    const auto socket = ref->video_sock.native_handle();
#endif
    if (!recv_ping(*session, video, session->video.handshake, session->video.peer, "video"sv)) {
      return;
    }

    // Enable local prioritization and QoS tagging on video traffic if requested by the client
    auto address = session->video.peer.address();
    session->video.qos = platf::enable_socket_qos(socket, address, session->video.peer.port(), platf::qos_data_type_e::video, session->config.videoQosType != 0);

    BOOST_LOG(debug) << "Start capturing Video"sv;
#ifdef BEAM_RUST_HOST
    video::capture(session->mail, session->config.monitor, session, ref->video_packets);
#else
    video::capture(session->mail, session->config.monitor, session);
#endif
  }

  void audioThread(session_t *session) {
    session->state.wait(session::state_e::STARTING, std::memory_order_acquire);
    if (session::state(*session) == session::state_e::STOPPED) return;
    auto fg = util::fail_guard([&]() {
      session::stop(*session);
    });

    auto &ref = session->broadcast_ref;
#ifdef BEAM_RUST_HOST
    constexpr bool video = false;
    const auto socket = ref->media.socket(video);
#else
    auto &video = ref->audio_pings;
    const auto socket = ref->audio_sock.native_handle();
#endif
    if (!recv_ping(*session, video, session->audio.handshake, session->audio.peer, "audio"sv)) {
      return;
    }

    // Enable local prioritization and QoS tagging on audio traffic if requested by the client
    auto address = session->audio.peer.address();
    session->audio.qos = platf::enable_socket_qos(socket, address, session->audio.peer.port(), platf::qos_data_type_e::audio, session->config.audioQosType != 0);

    BOOST_LOG(debug) << "Start capturing Audio"sv;
#ifdef BEAM_RUST_HOST
    audio::capture(session->mail, session->config.audio, session, ref->audio_packets);
#else
    audio::capture(session->mail, session->config.audio, session);
#endif
  }

  namespace session {
    std::atomic_uint running_sessions;
    static std::array<std::atomic_uint, 3> running_codecs {};
#ifdef BEAM_RUST_HOST
    static beam::rust_session::registry active_connections;
#else
    static beam::connections::registry active_connections;
#endif

    static crypto::PERM effective_permissions(crypto::PERM account, bool view, bool block_gamepad) {
#ifdef BEAM_RUST_HOST
      return beam::rust_session::permissions(account, view, block_gamepad);
#else
      return beam::access::effective_permissions(account, view, block_gamepad);
#endif
    }

    static void notify_session(const session_t &session, bool disconnected) {
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
      const auto user = beam::users::find(session.beam_user);
      // Re-read silent mode so changes during a session apply to its disconnect too.
      const bool silent = user ? user->silent : (!session.beam_user.empty() || session.beam_notification_silent);
      if (session.beam_auxiliary) {
        BOOST_LOG(debug) << "Beam: auxiliary window "sv << (disconnected ? "disconnected" : "connected")
                         << "; notification suppressed"sv;
      }
      const auto settings = beam::users::notifications();
#ifdef BEAM_RUST_HOST
      const bool allowed = beam::rust_session::notify(settings, disconnected, session.beam_moonlight, silent, user.has_value(), session.beam_auxiliary);
#else
      const bool allowed = settings.allows(disconnected, session.beam_moonlight, silent, user.has_value(), session.beam_auxiliary);
#endif
      if (allowed) {
        if (disconnected) system_tray::update_tray_client_disconnected(session.connection_label);
        else system_tray::update_tray_client_connected(session.connection_label);
      }
#endif
    }

    std::vector<std::string> connected_users() {
      return active_connections.snapshot();
    }

    unsigned int running_count() {
      return running_sessions.load(std::memory_order_relaxed);
    }

    std::array<unsigned, 3> codec_counts() {
      return {running_codecs[0].load(), running_codecs[1].load(), running_codecs[2].load()};
    }

    state_e state(session_t &session) {
      const auto phase = session.state.load(std::memory_order_acquire);
      return phase == state_e::STOPPING_GRACEFULLY ? state_e::STOPPING : phase;
    }

    std::string_view uuid(const session_t &session) {
      return session.device_uuid;
    }

    std::string_view channel(const session_t &session) {
      return session.beam_channel;
    }

    bool channel_match(const session_t &session, std::string_view value) {
      return channel(session) == value;
    }

    std::shared_ptr<beam::screens::capture_target_t> capture_target(const session_t &session) {
      return session.config.monitor.beam_target;
    }

    bool uuid_match(const session_t &session, const std::string_view& uuid) {
      return session.device_uuid == uuid;
    }

    crypto::PERM permissions(const session_t &session) {
      return session.permission.load(std::memory_order_relaxed);
    }

    void set_view_only(session_t &session, bool view, crypto::PERM account_permissions) {
      session.beam_view_only.store(view);
      session.permission.store(effective_permissions(account_permissions, view, session.beam_gamepad_blocked));
    }

    bool update_device_info(session_t& session, const std::string& name, const crypto::PERM& newPerm) {
      const auto effective = effective_permissions(newPerm, session.beam_view_only.load(), session.beam_gamepad_blocked);
      const auto previous = session.permission.exchange(effective, std::memory_order_relaxed);
      if (!!(previous & crypto::PERM::input_controller) && !(effective & crypto::PERM::input_controller)) {
        input::reset_gamepads(session.input);
      }
      if (!(newPerm & crypto::PERM::_allow_view)) {
        BOOST_LOG(debug) << "Session: View permission revoked for [" << session.device_name << "], disconnecting...";
        graceful_stop(session);
        return true;
      }

      BOOST_LOG(debug) << "Session: Permission updated for [" << session.device_name << "]";

      if (session.device_name != name) {
        BOOST_LOG(debug) << "Session: Device name changed from [" << session.device_name << "] to [" << name << "]";
        session.device_name = name;
      }

      return false;
    }

    static void request_stop(session_t &session, state_e next) {
      auto expected = state_e::RUNNING;
      if (!session.state.compare_exchange_strong(expected, next)) return;
      session.shutdown_event->raise(true);
      session.video.handshake.cancel();
      session.audio.handshake.cancel();
      rtsp_stream::launch_session_clear(session.launch_session_id);
#ifdef BEAM_RUST_HOST
      rtsp_stream::wake_session_cleanup();
#endif
    }

    void stop(session_t &session) {
      request_stop(session, state_e::STOPPING);
    }

    void graceful_stop(session_t &session) {
      request_stop(session, state_e::STOPPING_GRACEFULLY);
    }

    void join(session_t &session) {
      // Current Nvidia drivers have a bug where NVENC can deadlock the encoder thread with hardware-accelerated
      // GPU scheduling enabled. If this happens, we will terminate ourselves and the service can restart.
      // The alternative is that Sunshine can never start another session until it's manually restarted.
      auto task = []() {
        BOOST_LOG(fatal) << "Hang detected! Session failed to terminate in 10 seconds."sv;
        logging::log_flush();
        lifetime::debug_trap();
      };
      auto force_kill = task_pool.pushDelayed(task, 10s).task_id;
      auto fg = util::fail_guard([&force_kill]() {
        // Cancel the kill task if we manage to return from this function
        task_pool.cancel(force_kill);
      });

      BOOST_LOG(debug) << "Waiting for video to end..."sv;
      session.videoThread.join();
      BOOST_LOG(debug) << "Waiting for audio to end..."sv;
      session.audioThread.join();
#ifdef BEAM_RUST_HOST
      // A sender can still hold the session after both producers have exited.
      session.broadcast_ref->video_packets.retire(&session);
      session.broadcast_ref->audio_packets.retire(&session);
#endif
      BOOST_LOG(debug) << "Waiting for control to end..."sv;
      session.controlEnd.view();
      // Reset input on session stop to avoid stuck repeated keys
      BOOST_LOG(debug) << "Resetting Input..."sv;
      input::reset(session.input);

      if (!session.undo_cmds.empty()) {
        auto exec_thread = std::thread([cmd_list = session.undo_cmds]{
          for (auto &cmd : cmd_list) {
            std::error_code ec;
            auto env = proc::proc.get_env();
            boost::filesystem::path working_dir = proc::find_working_directory(cmd.cmd, env);
            auto child = platf::run_command(cmd.elevated, true, cmd.cmd, working_dir, env, nullptr, ec, nullptr);
            BOOST_LOG(info) << "Spawning client undo command ["sv << cmd.cmd << "] in ["sv << working_dir << ']';
            if (ec) {
              BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd.cmd << "]: System: "sv << ec.message();
            } else {
              child.detach();
            }
          }
        });

        exec_thread.detach();
      }

      // If this is the last session, invoke the platform callbacks
      const bool was_connected = active_connections.remove(&session);
      if (const auto codec = static_cast<unsigned>(session.config.monitor.videoFormat); codec < running_codecs.size()) {
        --running_codecs[codec];
      }
      if (--running_sessions == 0) {
        bool revert_display_config {config::video.dd.config_revert_on_disconnect};
        if (proc::proc.running()) {
          proc::proc.pause();
        } else {
          // We have no app running and also no clients anymore.
          revert_display_config = true;
        }

        if (revert_display_config) {
          display_device::revert_configuration();
        }

        platf::streaming_will_stop();
      }

      if (was_connected) notify_session(session, true);
      BOOST_LOG(debug) << "Session ended"sv;
    }

    int start(session_t &session, const boost::asio::ip::address &remote_address,
              const boost::asio::ip::address &local_address) {
      session.input = input::alloc(session.mail);

      session.broadcast_ref = broadcast.ref();
      if (!session.broadcast_ref) {
        return -1;
      }

      // A dual-stack listener reports IPv4 clients as mapped IPv6 addresses.
      // The packet info supplied to the UDP socket still needs an IPv4 source.
      session.rtsp_local_address = net::normalize_address(local_address);
      session.control.expected_peer_address = remote_address.to_string();
      BOOST_LOG(debug) << "Expecting incoming session connections from "sv << session.control.expected_peer_address;

      if (!(session.config.mlFeatureFlags & ML_FF_SESSION_ID_V1)) {
        session.legacy_ping_address = remote_address;
      }

      auto abort_start = [&]() {
        session.state.store(state_e::STOPPED, std::memory_order_release);
        session.state.notify_all();
        if (session.audioThread.joinable()) session.audioThread.join();
        if (session.videoThread.joinable()) session.videoThread.join();
        return -1;
      };
      try {
        session.audioThread = std::thread {audioThread, &session};
        session.videoThread = std::thread {videoThread, &session};
      } catch (const std::system_error &ex) {
        BOOST_LOG(error) << "Could not start media workers: "sv << ex.what();
        return abort_start();
      }

      auto &ctx = *session.broadcast_ref.get();
      auto &control = ctx.control_server;
#ifdef BEAM_RUST_HOST
      if (!beam_control_hub_register(control.sessions.get(), reinterpret_cast<std::uintptr_t>(&session),
          (session.config.mlFeatureFlags & ML_FF_SESSION_ID_V1) != 0, session.control.connect_data,
          control_address(session.control.expected_peer_address), config::stream.ping_timeout.count(),
          [](std::uintptr_t handle) noexcept {
            auto &entry = *reinterpret_cast<session_t *>(handle);
            auto &broadcast = *entry.broadcast_ref.get();
            broadcast.media.add(entry.ping_payload, entry.legacy_ping_address, entry.video.handshake, entry.audio.handshake);
            entry.state.store(state_e::RUNNING, std::memory_order_release);
          })) {
        return abort_start();
      }
#else
      {
        auto lg = control._sessions.lock();
        if (!control.accepting_sessions) return abort_start();
        // Route the first datagrams before allowing either worker to proceed.
        ctx.video_pings.add(session.ping_payload, session.legacy_ping_address, session.video.handshake);
        ctx.audio_pings.add(session.ping_payload, session.legacy_ping_address, session.audio.handshake);
        session.pingTimeout = std::chrono::steady_clock::now() + config::stream.ping_timeout;
        control._sessions->push_back(&session);
        session.state.store(state_e::RUNNING, std::memory_order_release);
      }
#endif
      session.state.notify_all();

      // If this is the first session, invoke the platform callbacks
      active_connections.add(&session, session.connection_label);
      if (const auto codec = static_cast<unsigned>(session.config.monitor.videoFormat); codec < running_codecs.size()) {
        ++running_codecs[codec];
      }
      if (++running_sessions == 1) {
        platf::streaming_will_start();
        proc::proc.resume();
      }
      notify_session(session, false);

      if (!session.do_cmds.empty()) {
        auto exec_thread = std::thread([cmd_list = session.do_cmds]{
          for (auto &cmd : cmd_list) {
            std::error_code ec;
            auto env = proc::proc.get_env();
            boost::filesystem::path working_dir = proc::find_working_directory(cmd.cmd, env);
            auto child = platf::run_command(cmd.elevated, true, cmd.cmd, working_dir, env, nullptr, ec, nullptr);
            BOOST_LOG(info) << "Spawning client do command ["sv << cmd.cmd << "] in ["sv << working_dir << ']';
            if (ec) {
              BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd.cmd << "]: System: "sv << ec.message();
            } else {
              child.detach();
            }
          }
        });

        exec_thread.detach();
      }

      return 0;
    }

    std::shared_ptr<beam::network::state_t> network_state(const session_t &session) {
      return session.config.monitor.beam_network;
    }

    std::uint32_t input_queue_delay(const session_t &session, std::uint64_t &samples, bool &capped) {
      return session.input ? input::queue_delay(*session.input, samples, capped) : 0;
    }

    bool drawing_allowed(const session_t &session) {
      return !session.beam_auxiliary &&
             session.state.load(std::memory_order_relaxed) == state_e::RUNNING;
    }

    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session) {
      auto session = std::make_shared<session_t>();

      auto mail = std::make_shared<safe::mail_raw_t>();

      session->shutdown_event = mail->event<bool>(mail::shutdown);
      session->launch_session_id = launch_session.id;
      session->device_name = launch_session.device_name;
      session->device_uuid = launch_session.unique_id;
      session->connection_label = beam::connections::label(launch_session.beam_user, launch_session.device_name);
      session->beam_user = launch_session.beam_user;
      session->beam_moonlight = launch_session.beam_moonlight;
      session->beam_channel = launch_session.beam_channel;
      session->beam_auxiliary = launch_session.beam_auxiliary;
      session->beam_gamepad_blocked = launch_session.beam_gamepad_blocked;
      if (const auto user = beam::users::find(session->beam_user)) session->beam_notification_silent = user->silent;
      session->beam_view_only.store(launch_session.beam_view_only);
      session->permission.store(effective_permissions(launch_session.perm, launch_session.beam_view_only, launch_session.beam_gamepad_blocked));

      BOOST_LOG(info) << "Beam: baseline transport for "sv << session->device_name
                      << ", configured FEC "sv << config::stream.fec_percentage << "%"sv;

      session->do_cmds = std::move(launch_session.client_do_cmds);
      session->undo_cmds = std::move(launch_session.client_undo_cmds);

      session->config = config;

      session->control.connect_data = launch_session.control_connect_data;
      session->control.feedback_queue = mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback);
      session->control.hdr_queue = mail->event<video::hdr_info_t>(mail::hdr);
      session->control.legacy_input_enc_iv = launch_session.iv;
#ifdef BEAM_RUST_HOST
      if (config.controlProtocolType == 13 && (config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2)) {
        session->control.cipher_v2.reset(beam_control_cipher_create(launch_session.gcm_key.data(), launch_session.gcm_key.size()));
        if (!session->control.cipher_v2) {
          BOOST_LOG(error) << "Invalid control encryption key"sv;
          return {};
        }
        BOOST_LOG(debug) << "Beam Rust control encryption active"sv;
      }
#endif
      session->control.cipher = crypto::cipher::gcm_t {
        launch_session.gcm_key,
        false
      };

      session->video.idr_events = mail->event<bool>(mail::idr);
      session->video.invalidate_ref_frames_events = mail->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames);
      session->video.lowseq = 0;
      session->ping_payload = launch_session.av_ping_payload;
      if (config.encryptionFlagsEnabled & SS_ENC_VIDEO) {
#ifdef BEAM_RUST_HOST
        session->video.cipher.reset(beam_video_cipher_create(launch_session.gcm_key.data(), launch_session.gcm_key.size()));
        if (!session->video.cipher) {
          BOOST_LOG(error) << "Invalid video encryption key"sv;
          return {};
        }
        BOOST_LOG(info) << "Video encryption enabled (Rust AES-GCM)"sv;
#else
        BOOST_LOG(info) << "Video encryption enabled"sv;
        session->video.cipher = crypto::cipher::gcm_t {
          launch_session.gcm_key,
          false
        };
        session->video.gcm_iv_counter = 0;
#endif
      }

#ifdef BEAM_RUST_HOST
      const bool encrypt_audio = config.encryptionFlagsEnabled & SS_ENC_AUDIO;
      std::uint32_t key_id = 0;
      if (encrypt_audio) {
        if (launch_session.iv.size() < sizeof(key_id) || launch_session.gcm_key.size() != 16) {
          BOOST_LOG(error) << "Invalid audio encryption key"sv;
          return {};
        }
        std::memcpy(&key_id, launch_session.iv.data(), sizeof(key_id));
        BOOST_LOG(info) << "Audio encryption enabled (Rust AES-CBC)"sv;
      }
      session->audio.packets.reset(beam_audio_packets_create(encrypt_audio ? launch_session.gcm_key.data() : nullptr,
        util::endian::big(key_id), config.audio.packetDuration));
#else
      util::buffer_t<char> shards {RTPA_TOTAL_SHARDS * audio_shard_capacity};
      util::buffer_t<uint8_t *> shards_p {RTPA_TOTAL_SHARDS};

      for (auto x = 0; x < RTPA_TOTAL_SHARDS; ++x) {
        shards_p[x] = (uint8_t *) &shards[x * audio_shard_capacity];
      }

      // Audio FEC spans multiple audio packets,
      // therefore its session specific
      session->audio.shards = std::move(shards);
      session->audio.shards_p = std::move(shards_p);

      session->audio.fec_packet.rtp.header = 0x80;
      session->audio.fec_packet.rtp.packetType = 127;
      session->audio.fec_packet.rtp.timestamp = 0;
      session->audio.fec_packet.rtp.ssrc = 0;

      session->audio.fec_packet.fecHeader.payloadType = 97;
      session->audio.fec_packet.fecHeader.ssrc = 0;

      session->audio.cipher = crypto::cipher::cbc_t {
        launch_session.gcm_key,
        true
      };
      session->audio.avRiKeyId = util::endian::big(*(std::uint32_t *) launch_session.iv.data());
      session->audio.sequenceNumber = 0;
      session->audio.timestamp = 0;

#endif

      session->control.peer = nullptr;

      session->mail = std::move(mail);

      return session;
    }
  }  // namespace session
}  // namespace stream

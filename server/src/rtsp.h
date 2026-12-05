/**
 * @file src/rtsp.h
 * @brief Declarations for RTSP streaming.
 */
#pragma once

// standard includes
#include <atomic>
#include <memory>
#include <list>
#include <vector>

// local includes
#include "crypto.h"
#include "thread_safe.h"

#ifdef _WIN32
  #include <windows.h>
#endif

// Resolve circular dependencies
namespace beam::screens { class capture_target_t; }
namespace stream {
  struct session_t;
}

namespace rtsp_stream {
  constexpr auto RTSP_SETUP_PORT = 21;

  struct launch_session_t {
    uint32_t id;

    crypto::aes_t gcm_key;
    crypto::aes_t iv;

    std::string av_ping_payload;
    uint32_t control_connect_data;

    std::string device_name;
    std::string beam_user;  ///< Account assigned by password login or Moonlight PIN pairing.
    std::string beam_pairing_revision;
    bool beam_moonlight = false;
    std::string beam_channel;
    bool beam_auxiliary = false;  ///< Validated additional window of an active authenticated session.
    int beam_recovery_kbps = 0;
    std::shared_ptr<beam::screens::capture_target_t> beam_target;
    std::string unique_id;
    crypto::PERM perm;

    bool input_only;
    bool host_audio;
    int width;
    int height;
    int fps;
    int gcmap;
    int surround_info;
    std::string surround_params;
    bool enable_hdr;
    bool enable_sops;
    bool virtual_display;
    uint32_t scale_factor;
    bool beam_gamepad_blocked = false;  ///< Optional per-stream controller restriction (for previews).
    bool beam_view_only = false;  ///< Beam: preserve the client's view-only choice on permission updates.

    std::optional<crypto::cipher::gcm_t> rtsp_cipher;
    bool rtsp_encrypted = false;
    std::string rtsp_url_scheme;
    uint32_t rtsp_iv_counter = 0;

    std::list<crypto::command_entry_t> client_do_cmds;
    std::list<crypto::command_entry_t> client_undo_cmds;

  };

  /** @brief Exclusive reservation while a GameStream launcher prepares its capture. */
  class launch_reservation_t {
  public:
    launch_reservation_t();
    ~launch_reservation_t();
    launch_reservation_t(const launch_reservation_t &) = delete;
    launch_reservation_t &operator=(const launch_reservation_t &) = delete;

    explicit operator bool() const { return acquired; }

    bool raise(std::shared_ptr<launch_session_t> session) const;

  private:
    bool acquired;
  };

  /**
   * @brief Clear state for the specified launch session.
   * @param launch_session_id The ID of the session to clear.
   */
  void launch_session_clear(uint32_t launch_session_id);

  /**
   * @brief Get the number of active sessions.
   * @return Count of active sessions.
   */
  int session_count();

  /// Read the registered count without waiting for media shutdown.
  int session_count_snapshot();

#ifdef BEAM_RUST_HOST
  /// Let the Rust listener sweep a session whose media threads are stopping.
  void wake_session_cleanup();
#endif

  std::shared_ptr<stream::session_t>
  find_session(const std::string_view& uuid);

  std::list<std::string>
  get_all_session_uuids();

  std::vector<std::shared_ptr<stream::session_t>> find_sessions(std::string_view uuid);
  std::shared_ptr<stream::session_t> find_channel_session(std::string_view uuid, std::string_view channel);

  /**
   * @brief Terminates all running streaming sessions.
   */
  void terminate_sessions();

  /**
   * @brief Runs the RTSP server loop.
   * @return false if the listener cannot bind or the server loop fails.
   */
  bool start();

#ifdef BEAM_RUST_HOST
  /** Wakes the RTSP worker when the Rust supervisor requests shutdown. */
  void request_stop();
#endif
}  // namespace rtsp_stream

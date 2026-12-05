#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include "../rtsp.h"

namespace beam::rtsp {
  enum class announce_result : std::uint8_t {
    unavailable,
    start,
    already_started,
  };
}

extern "C" {
  void *beam_pending_launch_new();
  void beam_pending_launch_free(void *pending);
  bool beam_pending_launch_reserve(const void *pending);
  void beam_pending_launch_release(const void *pending);
  beam::rtsp::announce_result beam_pending_launch_begin_announce(const void *pending, std::uint32_t id);
  void beam_pending_launch_finish_announce(const void *pending, std::uint32_t id, bool started);
  bool beam_pending_launch_raise(const void *pending, std::uint32_t id, std::uint32_t timeout_ms,
    void *owner, void (*release)(void *));
  void beam_pending_launch_clear(const void *pending, std::uint32_t id);
  void beam_pending_launch_view(const void *pending, void *output, void (*clone_into)(const void *, void *));
  std::uint32_t beam_pending_launch_wait_ms(const void *pending);
}

namespace beam::rtsp {
  class pending_launch_t {
  public:
    using session_ptr = std::shared_ptr<rtsp_stream::launch_session_t>;
    static constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max();

    bool reserve() { return beam_pending_launch_reserve(state_.get()); }
    void release() { beam_pending_launch_release(state_.get()); }

    announce_result begin_announce(std::uint32_t id) {
      return beam_pending_launch_begin_announce(state_.get(), id);
    }

    void finish_announce(std::uint32_t id, bool started) {
      beam_pending_launch_finish_announce(state_.get(), id, started);
    }

    bool raise(session_ptr session, std::chrono::milliseconds ttl) {
      const auto id = session->id;
      auto owner = std::make_unique<session_ptr>(std::move(session));
      const auto timeout = std::clamp<std::chrono::milliseconds::rep>(ttl.count(), 0, none - 1);
      return beam_pending_launch_raise(state_.get(), id, static_cast<std::uint32_t>(timeout),
        owner.release(), release_holder);
    }

    void clear(std::uint32_t id) {
      beam_pending_launch_clear(state_.get(), id);
    }

    session_ptr view() const {
      session_ptr result;
      beam_pending_launch_view(state_.get(), &result, clone_into);
      return result;
    }

    std::uint32_t wait_ms() const {
      return beam_pending_launch_wait_ms(state_.get());
    }

  private:
    static void release_holder(void *owner) {
      delete static_cast<session_ptr *>(owner);
    }

    static void clone_into(const void *owner, void *output) {
      *static_cast<session_ptr *>(output) = *static_cast<const session_ptr *>(owner);
    }

    std::unique_ptr<void, decltype(&beam_pending_launch_free)> state_ {
      beam_pending_launch_new(), beam_pending_launch_free
    };
  };
}

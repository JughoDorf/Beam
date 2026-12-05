#pragma once

#include <cstddef>
#include <cstdint>

namespace beam::app_lifecycle {
  enum class Step : std::uint8_t { prepare, mark_running, detached, main, undo, commit_preparation };
  enum class Result : std::uint8_t { done, permission_denied, failed };
  enum class State : std::uint8_t { idle, active, auto_detach, exited };
  enum class ExitNotice : std::uint8_t { immediate, declined, waiting, completed, timed_out };
  using Invoke = std::uint8_t (*)(void *, std::uint8_t, std::size_t) noexcept;
  struct Watch {
    bool (*group_running)(void *) noexcept;
    bool (*child_running)(void *) noexcept;
  };
  struct Group {
    bool (*running)(void *) noexcept;
    bool (*request_exit)(void *) noexcept;
    void (*force_close)(void *) noexcept;
    void (*detach_child)(void *) noexcept;
    void (*notice)(void *, std::uint8_t) noexcept;
  };
  struct Hooks {
    bool (*run)(void *, std::size_t) noexcept;
    void (*release)(void *) noexcept;
  };
  enum class HdrRead : std::uint8_t { pending, unavailable, off, on };
  struct HdrTask;
  struct HdrOperations {
    std::uint8_t (*read)(void *) noexcept;
    bool (*set)(void *, bool) noexcept;
  };

  extern "C" bool beam_app_launch(void *, Invoke, std::size_t prep_count, std::size_t detached_count, bool has_main);
  extern "C" void beam_app_rollback(void *, Invoke, std::size_t prepared);
  extern "C" std::uint8_t beam_app_observe(void *, const Watch *, bool is_detached, bool wait_all, bool has_child, bool auto_detach, std::int64_t elapsed_ms);
  extern "C" void beam_app_close_group(void *, const Group *, std::int64_t timeout_seconds);
  extern "C" void beam_app_hooks_reset(bool accepting);
  extern "C" std::uint64_t beam_app_hooks_generation();
  extern "C" bool beam_app_hooks_submit(void *, const Hooks *, std::size_t count, std::uint64_t generation);
  extern "C" HdrTask *beam_app_hdr_start(void *, const HdrOperations *, bool automatic, bool requested);
  extern "C" void beam_app_hdr_cancel(const HdrTask *);
  extern "C" void beam_app_hdr_finish(HdrTask *);
}

#pragma once

#include <cstdint>

namespace beam::windows_session {
  enum class event : std::int32_t {
    end_session,
    close_console,
    register_class_failed,
    create_window_failed,
    start_thread_failed,
    thread_timeout,
    register_console_failed,
  };

  using notify = void (*)(event, std::int32_t) noexcept;

  extern "C" void *beam_win32_session_start(notify callback) noexcept;
  extern "C" void beam_win32_session_stop_console(void *monitor) noexcept;
  extern "C" void beam_win32_session_free(void *monitor) noexcept;
}

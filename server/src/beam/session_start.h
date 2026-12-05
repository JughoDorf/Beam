/**
 * @file src/beam/session_start.h
 * @brief GameStream launch decisions and XML replies.
 */
#pragma once

#include <cstdint>

#ifdef BEAM_RUST_HOST
  #include "server_info_rust.h"
#endif

namespace beam::session_start {
  enum class Action : std::uint8_t {
    start,
    join,
    input_only,
    terminate,
    permission_denied,
    missing_parameter,
    app_busy,
    no_target,
  };

  struct Request {
    std::int64_t app;
    std::int64_t current;
    std::int64_t input_app;
    std::int64_t terminate_app;
    bool input_mode;
    bool input_uuid;
    bool terminate_uuid;
    bool has_uuid;
    bool matching_uuid;
    bool may_launch;
    bool may_view;
    bool has_parameters;
  };

  enum class Field : std::uint8_t {
    none,
    resume,
    gamesession,
    cancel,
  };

#ifdef BEAM_RUST_HOST
  struct Reply {
    server_info::Text message;
    server_info::Text url;
    std::uint16_t code;
    Field field;
    bool launch_busy;
  };

  static_assert(sizeof(void *) != 8 || (sizeof(Request) == 40 && sizeof(Reply) == 40));

  extern "C" Action beam_session_start_action(const Request *);
  extern "C" bool beam_session_start_reply(const Reply *, void *, server_info::Output);
#else
  inline Action beam_session_start_action(const Request *request) {
    const auto &state = *request;
    const bool input = state.input_mode && (state.app == state.input_app || state.input_uuid);
    const bool may_join = state.current > 0 && (!state.terminate_uuid || state.app != state.terminate_app) &&
                          (input || state.app == state.current || state.matching_uuid);
    if (!(may_join ? state.may_view : state.may_launch)) return Action::permission_denied;
    if (!state.has_parameters) return Action::missing_parameter;
    if (input) return Action::input_only;
    if ((state.input_mode && state.app == state.terminate_app) || state.terminate_uuid) return Action::terminate;
    if (state.current > 0 && state.current != state.input_app &&
        ((state.app > 0 && state.app != state.current) || (state.has_uuid && !state.matching_uuid))) return Action::app_busy;
    if (state.app <= 0 && !state.has_uuid) return Action::no_target;
    return state.app == state.current || state.matching_uuid ? Action::join : Action::start;
  }
#endif
}  // namespace beam::session_start

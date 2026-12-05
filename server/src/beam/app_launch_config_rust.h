#pragma once

#include "src/beam/server_info_rust.h"

namespace beam::app_launch_config {
  using server_info::Text;
  using server_info::Output;

  template<class T>
  struct List {
    const T *data;
    std::size_t len;
  };

  struct Hook {
    Text run;
    Text undo;
    bool elevated;
  };

  enum Flags : std::uint32_t {
    elevated = 1u << 0,
    auto_detach = 1u << 1,
    wait_all = 1u << 2,
    virtual_display = 1u << 3,
    app_identity = 1u << 4,
    per_client_identity = 1u << 5,
    client_commands = 1u << 6,
    terminate_on_pause = 1u << 7,
  };

  struct App {
    Text uuid, name, command, directory, output, image, gamepad;
    List<Hook> prep, state;
    List<Text> detached;
    std::uint32_t flags;
    std::int32_t scale, exit_timeout;
  };

  struct Callbacks {
    bool (*variable)(void *, Text name, void *, Output) noexcept;
    bool (*set_variable)(void *, Text name, Text value) noexcept;
    bool (*app)(void *, const App &) noexcept;
    Output warning;
  };

  static_assert(sizeof(void *) != 8 || (sizeof(Hook) == 40 && sizeof(App) == 176));
  extern "C" int beam_app_launch_config(Text path, List<Hook> prep, List<Hook> state, void *, const Callbacks &);
}  // namespace beam::app_launch_config

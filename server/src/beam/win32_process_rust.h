#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <windows.h>

#include "src/beam/server_info_rust.h"

namespace beam::win32_process {
  struct Wide {
    const wchar_t *data;
    std::size_t len;
  };

  inline Wide view(std::wstring_view text) noexcept {
    return {text.data(), text.size()};
  }

  struct PreparedEnvironment {
    void *owner;
    const wchar_t *block;
    Wide path;
  };

  using AddVariable = bool (*)(void *, server_info::Text, server_info::Text) noexcept;
  using EnumerateEnvironment = bool (*)(const void *, void *, AddVariable) noexcept;
  extern "C" std::uint32_t beam_win32_prepare_environment(HANDLE, const void *, EnumerateEnvironment, PreparedEnvironment *);
  extern "C" void beam_win32_free_environment(void *);

  struct Launch {
    HANDLE token;
    wchar_t *command;
    std::size_t command_len;
    Wide directory;
    Wide search_path;
    const void *environment;
    const STARTUPINFOW *startup;
    std::uint32_t flags;
    bool inherit_handles;
  };

  static_assert(sizeof(wchar_t) == 2 && (sizeof(void *) != 8 || sizeof(Launch) == 80));
  extern "C" std::size_t beam_win32_find_launch_file(Wide name, Wide directory, Wide search_path, wchar_t *result, std::size_t capacity);
  extern "C" std::uint32_t beam_win32_start_process(const Launch &, PROCESS_INFORMATION *);
}

#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

#include "src/beam/server_info_rust.h"

namespace beam::app_config {
  enum class Operation : std::uint32_t { read = 0, save = 2, reorder, remove };

  extern "C" bool beam_app_config(server_info::Text path, Operation operation, server_info::Text payload,
    void *context, server_info::Output output);

  inline std::string run(const std::string &path, Operation operation, std::string_view payload = {}) {
    const auto utf8 = std::filesystem::path(path).u8string();
    const server_info::Text file {reinterpret_cast<const char *>(utf8.data()), utf8.size()};
    std::string result;
    if (!beam_app_config(file, operation, server_info::view(payload), &result,
          [](void *output, const char *bytes, std::size_t length) noexcept {
            try {
              static_cast<std::string *>(output)->assign(bytes, length);
              return true;
            } catch (...) {
              return false;
            }
          })) {
      throw std::runtime_error(result.empty() ? "Application file operation failed" : result);
    }
    return result;
  }
}

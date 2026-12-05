#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <nlohmann/json.hpp>

extern "C" bool beam_state_update(const char *path, std::size_t path_len, const char *fields, std::size_t len);
extern "C" int beam_state_read_pairings(const char *path, std::size_t path_len, void *,
  bool (*)(void *, const std::uint8_t *, std::size_t) noexcept);

namespace beam::state_file {
  enum class ReadResult : int { failed = -1, missing = 0, loaded = 1 };

  inline ReadResult read_pairings(const std::string &path, nlohmann::json &root) {
    const auto utf8 = std::filesystem::path(path).u8string();
    return static_cast<ReadResult>(beam_state_read_pairings(reinterpret_cast<const char *>(utf8.data()), utf8.size(),
      &root, [](void *output, const std::uint8_t *bytes, std::size_t size) noexcept {
        try {
          *static_cast<nlohmann::json *>(output) = nlohmann::json::parse(bytes, bytes + size);
          return true;
        } catch (...) {
          return false;
        }
      }));
  }

  inline bool update(const std::string &path, const nlohmann::json &fields) {
    const auto utf8 = std::filesystem::path(path).u8string();
    const auto payload = fields.dump();
    return beam_state_update(reinterpret_cast<const char *>(utf8.data()), utf8.size(), payload.data(), payload.size());
  }
}

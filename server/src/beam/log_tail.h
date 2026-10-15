#pragma once

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace beam::logs {
  struct tail_t {
    std::string text;
    bool truncated = false;
    std::size_t bytes_read = 0;
  };

  // Both work and memory are bounded, even after hours of verbose logging.
  inline tail_t read_tail(const std::filesystem::path &path, std::size_t max_bytes = 512 * 1024,
                          std::size_t max_lines = 3000) {
    tail_t result;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto end = file ? file.tellg() : std::streampos(-1);
    if (end <= 0 || !max_bytes || !max_lines) return result;
    const auto size = static_cast<std::uintmax_t>(end);
    const auto start = size > max_bytes ? size - max_bytes : 0;
    // Read one preceding byte to distinguish a complete line from a partial one.
    const auto offset = start ? start - 1 : 0;
    file.seekg(static_cast<std::streamoff>(offset));
    result.text.resize(static_cast<std::size_t>(size - offset));
    file.read(result.text.data(), static_cast<std::streamsize>(result.text.size()));
    result.bytes_read = static_cast<std::size_t>(file.gcount());
    result.text.resize(result.bytes_read);
    if (start) {
      const auto newline = result.text.find('\n');
      result.text.erase(0, newline == std::string::npos ? result.text.size() : newline + 1);
      result.truncated = true;
    }
    std::size_t lines = !result.text.empty() && result.text.back() != '\n' ? 1 : 0;
    for (std::size_t i = result.text.size(); i > 0; --i) {
      if (result.text[i - 1] == '\n' && ++lines > max_lines) {
        result.text.erase(0, i);
        result.truncated = true;
        break;
      }
    }
    return result;
  }

  inline std::optional<std::string> etag(const std::filesystem::path &path, bool tail) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error) return std::nullopt;
    const auto modified = std::filesystem::last_write_time(path, error);
    if (error) return std::nullopt;
    return std::string("W/\"beam-log-") + (tail ? "tail-" : "full-") + std::to_string(size) + "-" +
           std::to_string(modified.time_since_epoch().count()) + "\"";
  }
}

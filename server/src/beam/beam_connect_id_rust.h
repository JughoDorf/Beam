#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>

#include "server_info_rust.h"

namespace beam::connect_id {
  enum class Status : std::int32_t { invalid = -2, failed = -1, missing = 0, present = 1 };
  struct Identity {
    std::array<char, 37> network;
    std::array<char, 64> secret;
    std::array<std::uint8_t, 4> subnet;
  };
  extern "C" Status beam_connect_reserved_id(server_info::Text, bool create, char *);
  extern "C" bool beam_connect_random_id(char *);
  extern "C" bool beam_connect_derive_id(server_info::Text, Identity *);

  inline std::string stored(const std::filesystem::path &directory, bool create) {
    auto path = directory.u8string();
    std::array<char, 9> digits;
    const server_info::Text view {reinterpret_cast<const char *>(path.data()), path.size()};
    switch (beam_connect_reserved_id(view, create, digits.data())) {
      case Status::present:
        return {digits.data(), digits.size()};
      case Status::missing:
        return {};
      case Status::invalid:
        throw std::runtime_error("Invalid reserved Beam ID");
      case Status::failed:
        throw std::runtime_error(create ? "Cannot reserve Beam ID" : "Cannot read reserved Beam ID");
    }
    throw std::runtime_error("Invalid Beam ID storage response");
  }

  inline std::string random() {
    std::array<char, 9> digits;
    if (!beam_connect_random_id(digits.data())) throw std::runtime_error("Cannot create a Beam ID");
    return {digits.data(), digits.size()};
  }

  inline Identity derive(std::string_view id) {
    Identity identity;
    if (!beam_connect_derive_id(server_info::view(id), &identity)) {
      throw std::invalid_argument("Invalid Beam ID");
    }
    return identity;
  }
}

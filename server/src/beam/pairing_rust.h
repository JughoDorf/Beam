#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

extern "C" {
  void *beam_pairing_create(const std::uint8_t *salt, const char *pin, std::size_t length);
  void beam_pairing_free(void *exchange);
  bool beam_pairing_challenge(void *exchange, const char *encrypted, const char *signature, std::size_t length, std::uint8_t *output);
  bool beam_pairing_response(void *exchange, const char *encrypted, char *output);
  bool beam_pairing_verify(void *exchange, const char *secret, const char *signature, std::size_t length);
}

namespace beam::pairing {
  class exchange_t {
  public:
    bool begin(const std::array<std::uint8_t, 16> &salt, std::string_view pin) {
      handle_.reset(beam_pairing_create(salt.data(), pin.data(), pin.size()));
      return bool(handle_);
    }

    bool challenge(std::string_view encrypted, std::string_view signature, std::array<std::uint8_t, 48> &output) {
      return encrypted.size() == 16 && beam_pairing_challenge(handle_.get(), encrypted.data(), signature.data(), signature.size(), output.data());
    }

    bool response(std::string_view encrypted, std::array<char, 16> &secret) {
      return encrypted.size() == 32 && beam_pairing_response(handle_.get(), encrypted.data(), secret.data());
    }

    bool verify(std::string_view secret, std::string_view signature) {
      return secret.size() == 16 && beam_pairing_verify(handle_.get(), secret.data(), signature.data(), signature.size());
    }

  private:
    std::unique_ptr<void, decltype(&beam_pairing_free)> handle_ {nullptr, beam_pairing_free};
  };
}

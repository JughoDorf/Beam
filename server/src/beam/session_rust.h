#pragma once

#include <cstdint>
#include <exception>
#include <string>
#include <utility>
#include <vector>

#include "src/beam/access.h"
#include "src/beam/users.h"

extern "C" {
  std::uint32_t beam_session_permissions(std::uint32_t, std::uint32_t, std::uint32_t, bool, bool);
  bool beam_session_notify(bool, bool, bool, bool, bool);
  void beam_session_register(std::uintptr_t, const std::uint8_t *, std::size_t);
  bool beam_session_unregister(std::uintptr_t);
  void beam_session_labels(void *, void (*)(void *, const std::uint8_t *, std::size_t) noexcept);
}

namespace beam::rust_session {
  inline auto permissions(crypto::PERM account, bool view, bool block_gamepad) {
    using crypto::PERM;
    return static_cast<PERM>(beam_session_permissions(static_cast<std::uint32_t>(account),
      static_cast<std::uint32_t>(access::desktop_inputs | PERM::clipboard_set | PERM::clipboard_read),
      static_cast<std::uint32_t>(PERM::input_controller), view, block_gamepad));
  }

  inline bool notify(const users::notifications_t &settings, bool disconnect, bool pin,
                     bool silent, bool assigned, bool auxiliary) {
    return beam_session_notify(pin ? settings.moonlight : settings.beam,
      disconnect ? settings.disconnected : settings.connected, silent, assigned, auxiliary);
  }

  class registry {
  public:
    void add(const void *session, const std::string &name) {
      beam_session_register(reinterpret_cast<std::uintptr_t>(session),
        reinterpret_cast<const std::uint8_t *>(name.data()), name.size());
    }

    bool remove(const void *session) {
      return beam_session_unregister(reinterpret_cast<std::uintptr_t>(session));
    }

    std::vector<std::string> snapshot() const {
      struct result_t {
        std::vector<std::string> labels;
        std::exception_ptr error;
      } result;
      beam_session_labels(&result, [](void *context, const std::uint8_t *bytes, std::size_t length) noexcept {
        auto &output = *static_cast<result_t *>(context);
        if (output.error) return;
        try {
          output.labels.emplace_back(reinterpret_cast<const char *>(bytes), length);
        } catch (...) {
          output.error = std::current_exception();
        }
      });
      if (result.error) std::rethrow_exception(result.error);
      return std::move(result.labels);
    }
  };
} // namespace beam::rust_session

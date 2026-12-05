/** @file src/beam/users_rust.h
 * Adapter for the Rust account store. Included by users.cpp in the Rust host build.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <nlohmann/json.hpp>

#include "src/beam/users.h"
#include "src/logging.h"
#include "src/platform/common.h"

extern "C" {
  struct beam_accounts_reply {
    std::uint8_t *data;
    std::size_t len;
  };
  beam_accounts_reply beam_accounts_call(const std::uint8_t *request, std::size_t len,
                                          const std::uint8_t *password, std::size_t password_len);
  void beam_accounts_free(beam_accounts_reply reply);
  bool beam_account_accepts_pairing(const char *name, std::size_t length,
                                    const char *revision, std::size_t revision_length);
}

namespace beam::users {
  namespace {
    using nlohmann::json;

    struct account_reply {
      json value;
      std::string error;
    };

    account_reply invoke(const json &request, std::string_view password = {}) {
      try {
        const auto input = request.dump();
        struct response_buffer {
          beam_accounts_reply reply;
          ~response_buffer() { beam_accounts_free(reply); }
        } buffer {beam_accounts_call(reinterpret_cast<const std::uint8_t *>(input.data()), input.size(),
                                     reinterpret_cast<const std::uint8_t *>(password.data()), password.size())};
        if (buffer.reply.data && buffer.reply.len) {
          auto reply = json::parse(buffer.reply.data, buffer.reply.data + buffer.reply.len);
          if (reply.contains("value")) return {std::move(reply.at("value")), {}};
          return {nullptr, reply.at("error").get<std::string>()};
        }
      } catch (const std::exception &) {
        // Invalid input can include client strings. Keep it out of diagnostics.
      }
      return {nullptr, "Ошибка хранилища учётных записей Beam"};
    }

    user_t read_user(const json &data) {
      return {data.at("name").get<std::string>(), data.at("salt").get<std::string>(),
              data.at("iterations").get<int>(), data.at("key").get<std::string>(),
              data.at("control").get<bool>(), data.at("gamepad").get<bool>(),
              data.at("drawing").get<bool>(), data.at("displays").get<std::vector<std::string>>(),
              data.at("enabled").get<bool>(), data.at("silent").get<bool>(),
              data.value("pairing_revision", std::string {})};
    }

    bool boolean(const account_reply &reply) {
      return reply.value.is_boolean() && reply.value.get<bool>();
    }

    std::string text(const account_reply &reply) {
      return reply.value.is_string() ? reply.value.get<std::string>() : std::string {};
    }
  }  // namespace

  void load() {
    const auto path = (platf::appdata() / "beam_users.json").u8string();
    const std::string utf8(path.begin(), path.end());
    const auto reply = invoke({{"op", "load"}, {"path", utf8}});
    if (reply.error.empty()) {
      BOOST_LOG(info) << "Beam: users loaded by Rust: " << reply.value.get<std::size_t>();
    } else {
      BOOST_LOG(error) << "Beam: " << reply.error;
    }
  }

  std::optional<user_t> find(std::string_view name) {
    const auto reply = invoke({{"op", "find"}, {"name", name}});
    return reply.value.is_object() ? std::optional {read_user(reply.value)} : std::nullopt;
  }

  bool accepts_pairing(std::string_view name, std::string_view revision) {
    return beam_account_accepts_pairing(name.data(), name.size(), revision.data(), revision.size());
  }

  std::vector<user_t> list() {
    const auto reply = invoke({{"op", "list"}});
    std::vector<user_t> users;
    if (reply.value.is_array()) {
      users.reserve(reply.value.size());
      for (const auto &item : reply.value) users.push_back(read_user(item));
    }
    return users;
  }

  std::string save(const user_t &user, std::string_view old_name, std::string_view password) {
    const json data {{"name", user.name}, {"control", user.control}, {"gamepad", user.gamepad},
                     {"drawing", user.drawing}, {"displays", user.displays}, {"enabled", user.enabled}, {"silent", user.silent}};
    return invoke({{"op", "save"}, {"user", data}, {"old_name", old_name}}, password).error;
  }

  bool remove(std::string_view name) {
    const auto reply = invoke({{"op", "remove"}, {"name", name}});
    if (!reply.error.empty()) BOOST_LOG(error) << "Beam: " << reply.error;
    return boolean(reply);
  }

  std::string derive_key(std::string_view password, std::string_view salt_hex, int iterations) {
    return text(invoke({{"op", "derive"}, {"salt", salt_hex}, {"iterations", iterations}}, password));
  }

  std::string decoy_salt(std::string_view name) {
    return text(invoke({{"op", "decoy"}, {"name", name}}));
  }

  bool attempt_started(std::string_view name, std::string_view address) {
    return boolean(invoke({{"op", "attempt"}, {"name", name}, {"address", address}}));
  }

  void attempt_succeeded(std::string_view name, std::string_view address) {
    invoke({{"op", "succeeded"}, {"name", name}, {"address", address}});
  }

  bool display_allowed(const user_t &user, std::string_view device_id) {
    return user.displays.empty() || std::ranges::find(user.displays, device_id) != user.displays.end();
  }

  notifications_t notifications() {
    const auto reply = invoke({{"op", "notifications"}});
    const auto &value = reply.value;
    if (!value.is_object()) return {};
    return {value.at("beam").get<bool>(), value.at("moonlight").get<bool>(),
            value.at("connected").get<bool>(), value.at("disconnected").get<bool>()};
  }

  void set_notifications(const notifications_t &settings) {
    const json data {{"beam", settings.beam}, {"moonlight", settings.moonlight},
                     {"connected", settings.connected}, {"disconnected", settings.disconnected}};
    const auto reply = invoke({{"op", "set_notifications"}, {"settings", data}});
    if (!reply.error.empty()) BOOST_LOG(error) << "Beam: " << reply.error;
  }

  bool moonlight_enabled() {
    return boolean(invoke({{"op", "moonlight"}}));
  }

  bool set_moonlight_enabled(bool enabled) {
    return invoke({{"op", "set_moonlight"}, {"enabled", enabled}}).error.empty();
  }
}  // namespace beam::users

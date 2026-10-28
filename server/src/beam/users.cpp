/**
 * @file src/beam/users.cpp
 * @brief Definitions for Beam user accounts.
 */
// standard includes
#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

// lib includes
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

// local includes
#include "src/beam/users.h"
#include "src/logging.h"
#include "src/platform/common.h"

using namespace std::literals;

namespace beam::users {
  namespace fs = std::filesystem;

  namespace {
    std::mutex store_mutex;
    std::vector<user_t> store;
    std::string secret;  ///< Random per-server value for decoy salts.
    notifications_t notify;  ///< Notifications shown on this computer.
    bool moonlight = true;

    /**
     * @brief Throttle window and limit: after this many unfinished attempts
     * within the window, further attempts are refused until old ones age out.
     */
    constexpr auto ATTEMPT_WINDOW = std::chrono::minutes {5};
    constexpr std::size_t MAX_ATTEMPTS_PER_NAME = 5;
    constexpr std::size_t MAX_ATTEMPTS_PER_ADDRESS = 10;

    std::mutex attempts_mutex;
    std::map<std::string, std::deque<std::chrono::steady_clock::time_point>, std::less<>> attempts_by_name;
    std::map<std::string, std::deque<std::chrono::steady_clock::time_point>, std::less<>> attempts_by_address;

    fs::path store_path() {
      return platf::appdata() / "beam_users.json";
    }

    std::string to_hex(const unsigned char *data, std::size_t size) {
      static constexpr char digits[] = "0123456789abcdef";
      std::string out;
      out.reserve(size * 2);
      for (std::size_t i = 0; i < size; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0xF]);
      }
      return out;
    }

    std::vector<unsigned char> from_hex(std::string_view hex) {
      auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') {
          return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
          return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
          return c - 'A' + 10;
        }
        return -1;
      };

      std::vector<unsigned char> out;
      if (hex.size() % 2) {
        return out;
      }
      out.reserve(hex.size() / 2);
      for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
          return {};
        }
        out.push_back(static_cast<unsigned char>(hi << 4 | lo));
      }
      return out;
    }

    std::string random_hex(std::size_t bytes) {
      std::vector<unsigned char> buf(bytes);
      RAND_bytes(buf.data(), static_cast<int>(buf.size()));
      return to_hex(buf.data(), buf.size());
    }

    /**
     * @brief Write the store atomically. The caller holds `store_mutex`.
     */
    bool write_store() {
      nlohmann::json users = nlohmann::json::array();
      for (const auto &user : store) {
        users.push_back({
          {"name", user.name},
          {"salt", user.salt},
          {"iterations", user.iterations},
          {"key", user.key},
          {"control", user.control},
          {"gamepad", user.gamepad},
          {"drawing", user.drawing},
          {"drawing_seconds", user.drawing_seconds},
          {"displays", user.displays},
          {"enabled", user.enabled},
          {"silent", user.silent},
        });
      }
      nlohmann::json root {
        {"version", 1},
        {"secret", secret},
        {"notify", {{"beam", notify.beam}, {"moonlight", notify.moonlight}, {"connected", notify.connected}, {"disconnected", notify.disconnected}}},
        {"moonlight", moonlight},
        {"users", std::move(users)},
      };

      const auto path = store_path();
      auto tmp = path;
      tmp += ".tmp";
      try {
        {
          std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
          out << root.dump(2);
          if (!out) {
            BOOST_LOG(error) << "Beam: couldn't write "sv << tmp.string();
            return false;
          }
        }
        fs::rename(tmp, path);
      } catch (const std::exception &e) {
        BOOST_LOG(error) << "Beam: couldn't save users: "sv << e.what();
        return false;
      }
      return true;
    }

    void prune(std::deque<std::chrono::steady_clock::time_point> &list, std::chrono::steady_clock::time_point now) {
      while (!list.empty() && now - list.front() > ATTEMPT_WINDOW) {
        list.pop_front();
      }
    }

    bool valid_name(std::string_view name) {
      if (name.empty() || name.size() > 64) {
        return false;
      }
      return std::ranges::none_of(name, [](char c) {
        return static_cast<unsigned char>(c) < 0x20;
      });
    }
  }  // namespace

  void load() {
    std::lock_guard lock {store_mutex};
    store.clear();
    secret.clear();
    notify = {};
    moonlight = true;

    const auto path = store_path();
    if (fs::exists(path)) {
      try {
        std::ifstream in(path, std::ios::binary);
        const auto root = nlohmann::json::parse(in);
        secret = root.value("secret", ""s);
        moonlight = root.value("moonlight", true);
        if (const auto it = root.find("notify"); it != root.end() && it->is_object()) {
          notify.beam = it->value("beam", true);
          notify.moonlight = it->value("moonlight", true);
          notify.connected = it->value("connected", true);
          notify.disconnected = it->value("disconnected", true);
        }
        for (const auto &node : root.value("users", nlohmann::json::array())) {
          user_t user;
          user.name = node.value("name", ""s);
          user.salt = node.value("salt", ""s);
          user.iterations = node.value("iterations", DEFAULT_ITERATIONS);
          user.key = node.value("key", ""s);
          user.control = node.value("control", true);
          // Preserve old grants: existing viewers gain no new input permission.
          user.gamepad = node.value("gamepad", user.control);
          user.drawing = node.value("drawing", user.name == "admin");
          user.drawing_seconds = std::clamp(node.value("drawing_seconds", 5), 1, 60);
          user.displays = node.value("displays", std::vector<std::string> {});
          user.enabled = node.value("enabled", true);
          user.silent = node.value("silent", false);
          if (valid_name(user.name) && !user.salt.empty() && !user.key.empty()) {
            store.push_back(std::move(user));
          }
        }
      } catch (const std::exception &e) {
        BOOST_LOG(error) << "Beam: couldn't read "sv << path.string() << ": "sv << e.what();
      }
    }

    if (secret.empty()) {
      secret = random_hex(32);
      write_store();
    }
    BOOST_LOG(info) << "Beam: users loaded: "sv << store.size();
  }

  std::optional<user_t> find(std::string_view name) {
    std::lock_guard lock {store_mutex};
    const auto it = std::ranges::find(store, name, &user_t::name);
    if (it == store.end()) {
      return std::nullopt;
    }
    return *it;
  }

  std::vector<user_t> list() {
    std::lock_guard lock {store_mutex};
    return store;
  }

  std::string save(const user_t &user, std::string_view old_name, std::string_view password) {
    if (!valid_name(user.name)) {
      return "Имя пользователя должно быть от 1 до 64 символов";
    }
    if (!password.empty() && password.size() < MIN_PASSWORD_LENGTH) {
      return "Пароль должен быть не короче " + std::to_string(MIN_PASSWORD_LENGTH) + " символов";
    }

    std::lock_guard lock {store_mutex};
    auto existing = old_name.empty() ? store.end() : std::ranges::find(store, old_name, &user_t::name);
    if (!old_name.empty() && existing == store.end()) {
      return "Пользователь не найден";
    }
    if (user.name != old_name && std::ranges::find(store, user.name, &user_t::name) != store.end()) {
      return "Пользователь с таким именем уже есть";
    }
    if (existing == store.end() && password.empty()) {
      return "Задайте пароль";
    }

    user_t stored = existing == store.end() ? user_t {} : *existing;
    stored.name = user.name;
    stored.control = user.control;
    stored.gamepad = user.gamepad;
    stored.drawing = user.drawing;
    stored.drawing_seconds = std::clamp(user.drawing_seconds, 1, 60);
    stored.displays = user.displays;
    stored.enabled = user.enabled;
    stored.silent = user.silent;
    if (!password.empty()) {
      stored.salt = random_hex(16);
      stored.iterations = DEFAULT_ITERATIONS;
      stored.key = derive_key(password, stored.salt, stored.iterations);
      if (stored.key.empty()) {
        return "Не удалось вычислить ключ пароля";
      }
    }

    if (existing == store.end()) {
      store.push_back(std::move(stored));
    } else {
      *existing = std::move(stored);
    }
    return write_store() ? ""s : "Не удалось сохранить файл пользователей"s;
  }

  bool remove(std::string_view name) {
    std::lock_guard lock {store_mutex};
    const auto removed = std::erase_if(store, [&](const user_t &user) {
      return user.name == name;
    });
    if (removed) {
      write_store();
    }
    return removed > 0;
  }

  std::string derive_key(std::string_view password, std::string_view salt_hex, int iterations) {
    const auto salt = from_hex(salt_hex);
    if (salt.empty() || iterations < 1) {
      return {};
    }

    unsigned char key[32];
    if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(), static_cast<int>(salt.size()), iterations, EVP_sha256(), sizeof(key), key) != 1) {
      return {};
    }
    return to_hex(key, sizeof(key));
  }

  std::string decoy_salt(std::string_view name) {
    std::string material;
    {
      std::lock_guard lock {store_mutex};
      material = secret;
    }
    material.push_back('\0');
    material.append(name);

    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(material.data()), material.size(), digest);
    return to_hex(digest, 16);
  }

  bool attempt_allowed(std::string_view name, std::string_view address) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock {attempts_mutex};

    auto check = [&](auto &map, std::string_view key, std::size_t limit) {
      const auto it = map.find(key);
      if (it == map.end()) {
        return true;
      }
      prune(it->second, now);
      return it->second.size() < limit;
    };
    return check(attempts_by_name, name, MAX_ATTEMPTS_PER_NAME) && check(attempts_by_address, address, MAX_ATTEMPTS_PER_ADDRESS);
  }

  void attempt_started(std::string_view name, std::string_view address) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock {attempts_mutex};
    attempts_by_name[std::string {name}].push_back(now);
    attempts_by_address[std::string {address}].push_back(now);
  }

  void attempt_succeeded(std::string_view name, std::string_view address) {
    std::lock_guard lock {attempts_mutex};
    if (const auto it = attempts_by_name.find(name); it != attempts_by_name.end()) {
      attempts_by_name.erase(it);
    }
    if (const auto it = attempts_by_address.find(address); it != attempts_by_address.end()) {
      attempts_by_address.erase(it);
    }
  }

  bool display_allowed(const user_t &user, std::string_view device_id) {
    return user.displays.empty() || std::ranges::find(user.displays, device_id) != user.displays.end();
  }

  notifications_t notifications() {
    std::lock_guard lock {store_mutex};
    return notify;
  }

  void set_notifications(const notifications_t &settings) {
    std::lock_guard lock {store_mutex};
    notify = settings;
    write_store();
  }

  bool moonlight_enabled() {
    std::lock_guard lock {store_mutex};
    return moonlight;
  }

  bool set_moonlight_enabled(bool enabled) {
    std::lock_guard lock {store_mutex};
    const bool previous = moonlight;
    moonlight = enabled;
    if (!write_store()) {
      moonlight = previous;
      return false;
    }
    return true;
  }

}  // namespace beam::users

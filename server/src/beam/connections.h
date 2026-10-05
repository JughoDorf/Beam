/**
 * @file src/beam/connections.h
 * @brief Active session labels for the tray, independent of capture and shell locks.
 */
#pragma once

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace beam::connections {
  /** @brief Preserve the account identity; PIN sessions identify their device. */
  inline std::string label(const std::string &user, const std::string &device) {
    if (user.empty()) return device.empty() ? "Moonlight" : device;
    return device.empty() || device == user ? user : user + " (" + device + ")";
  }

  /** @brief Keep UTF-8 account labels; the platform backend bounds the tooltip. */
  inline std::string tooltip(const std::vector<std::string> &users) {
    if (users.empty()) return "Beam — нет активных подключений";
    std::string result = "Beam — подключены (" + std::to_string(users.size()) + "): ";
    for (size_t i = 0; i < users.size(); ++i) {
      if (i) result += ", ";
      result += users[i];
    }
    return result;
  }

  /** @brief Register only successful stream starts; copy before doing any UI work. */
  class registry {
  public:
    void add(const void *session, const std::string &name) {
      std::lock_guard lock(mutex_);
      sessions_.insert_or_assign(session, name);
    }

    bool remove(const void *session) {
      std::lock_guard lock(mutex_);
      return sessions_.erase(session) != 0;
    }

    std::vector<std::string> snapshot() const {
      std::lock_guard lock(mutex_);
      std::vector<std::string> result;
      result.reserve(sessions_.size());
      for (const auto &[session, name] : sessions_) result.push_back(name);
      return result;
    }

  private:
    mutable std::mutex mutex_;
    std::map<const void *, std::string> sessions_;
  };
}  // namespace beam::connections

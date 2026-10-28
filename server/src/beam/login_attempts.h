/**
 * @file src/beam/login_attempts.h
 * @brief Bounded, expiring history of unfinished logins. Caller supplies the lock and clock.
 */
#pragma once

#include <chrono>
#include <deque>
#include <map>
#include <string>
#include <string_view>

namespace beam::users {
  class login_attempts_t {
  public:
    using clock = std::chrono::steady_clock;
    static constexpr auto window = std::chrono::minutes {5};
    static constexpr std::size_t max_keys = 4096;

    /** Check and reserve one attempt atomically under the caller's mutex.
     * Active entries are never evicted to make room for a new name/address. */
    bool start(std::string_view name, std::string_view address, clock::time_point now) {
      if (name.empty() || name.size() > 64 || address.empty() || address.size() > 128) {
        return false;
      }
      const bool full = names_.size() >= max_keys || addresses_.size() >= max_keys;
      if (!swept_ || now - last_sweep_ >= std::chrono::seconds {30} ||
          (full && now - last_sweep_ >= std::chrono::seconds {1})) {
        sweep(names_, now);
        sweep(addresses_, now);
        last_sweep_ = now;
        swept_ = true;
      }
      if (!allowed(names_, name, 5, now) || !allowed(addresses_, address, 10, now)) {
        return false;
      }
      names_[std::string {name}].push_back(now);
      addresses_[std::string {address}].push_back(now);
      return true;
    }

    /** A successful login removes the matching histories, as before. */
    void succeeded(std::string_view name, std::string_view address) {
      if (const auto it = names_.find(name); it != names_.end()) names_.erase(it);
      if (const auto it = addresses_.find(address); it != addresses_.end()) addresses_.erase(it);
    }

    std::size_t names() const { return names_.size(); }
    std::size_t addresses() const { return addresses_.size(); }

  private:
    using history_t = std::deque<clock::time_point>;
    using map_t = std::map<std::string, history_t, std::less<>>;
    static void prune(history_t &history, clock::time_point now) {
      while (!history.empty() && now - history.front() > window) history.pop_front();
    }
    static void sweep(map_t &entries, clock::time_point now) {
      for (auto it = entries.begin(); it != entries.end();) {
        prune(it->second, now);
        if (it->second.empty()) it = entries.erase(it);
        else ++it;
      }
    }
    static bool allowed(map_t &entries, std::string_view key, std::size_t limit, clock::time_point now) {
      const auto it = entries.find(key);
      if (it == entries.end()) return entries.size() < max_keys;
      prune(it->second, now);
      return it->second.size() < limit;
    }
    map_t names_, addresses_;
    clock::time_point last_sweep_ {};
    bool swept_ = false;
  };
}

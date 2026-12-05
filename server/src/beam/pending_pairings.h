#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "src/nvhttp.h"

#ifdef BEAM_RUST_HOST
  #include "src/beam/server_info_rust.h"
#else
  #include <algorithm>
  #include <string>
  #include <unordered_map>
#endif

namespace beam::pending_pairings {
  using session = nvhttp::pair_session_t;

  struct View {
    session *value;
    std::uint32_t seconds_left;
  };

#ifdef BEAM_RUST_HOST
  struct Index;
  extern "C" Index *beam_pending_pairings_new();
  extern "C" void beam_pending_pairings_free(Index *);
  extern "C" std::uint32_t beam_pending_pairings_lifetime_seconds();
  extern "C" bool beam_pending_pairings_can_add(const Index *, server_info::Text, bool);
  extern "C" bool beam_pending_pairings_add(Index *, server_info::Text, bool, session *,
    void (*)(session *) noexcept, session **);
  extern "C" session *beam_pending_pairings_find(const Index *, server_info::Text);
  extern "C" session *beam_pending_pairings_take(Index *, server_info::Text);
  extern "C" session *beam_pending_pairings_take_expired(Index *);
  extern "C" session *beam_pending_pairings_take_moonlight(Index *);
  extern "C" std::size_t beam_pending_pairings_snapshot(const Index *, View *, std::size_t);
  extern "C" void beam_pending_pairings_clear(Index *);
#endif

  // All ownership transfers and uses of borrowed sessions hold pairing_mutex.
  class Registry {
  public:
    static std::chrono::seconds lifetime() {
#ifdef BEAM_RUST_HOST
      return std::chrono::seconds {beam_pending_pairings_lifetime_seconds()};
#else
      return std::chrono::minutes {5};
#endif
    }

    bool can_add(std::string_view id, bool moonlight) const {
#ifdef BEAM_RUST_HOST
      return beam_pending_pairings_can_add(index.get(), server_info::view(id), moonlight);
#else
      if (id.empty() || id.size() > 128) return false;
      const auto existing = pending.find(std::string {id});
      return (existing != pending.end() && existing->second.value->moonlight == moonlight) ||
             std::ranges::count_if(pending, [&](const auto &entry) {
               return entry.second.value->moonlight == moonlight;
             }) < 16;
#endif
    }

    session *add(session value, std::unique_ptr<session> &replaced) {
      auto owner = std::make_unique<session>(std::move(value));
      auto *current = owner.get();
      const auto &id = current->client.uniqueID;
#ifdef BEAM_RUST_HOST
      session *previous = nullptr;
      const bool added = beam_pending_pairings_add(index.get(), server_info::view(id), current->moonlight,
        owner.release(), [](session *item) noexcept { delete item; }, &previous);
      replaced.reset(previous);
      return added ? current : nullptr;
#else
      if (!can_add(id, current->moonlight)) return nullptr;
      auto &entry = pending[id];
      replaced = std::move(entry.value);
      entry = {std::move(owner), std::chrono::steady_clock::now() + lifetime()};
      return current;
#endif
    }

    session *find(std::string_view id) const {
#ifdef BEAM_RUST_HOST
      return beam_pending_pairings_find(index.get(), server_info::view(id));
#else
      const auto entry = pending.find(std::string {id});
      return entry != pending.end() && entry->second.expires > std::chrono::steady_clock::now()
        ? entry->second.value.get() : nullptr;
#endif
    }

    std::unique_ptr<session> take(std::string_view id) {
#ifdef BEAM_RUST_HOST
      return std::unique_ptr<session> {beam_pending_pairings_take(index.get(), server_info::view(id))};
#else
      auto removed = pending.extract(std::string {id});
      return removed.empty() ? nullptr : std::move(removed.mapped().value);
#endif
    }

    std::unique_ptr<session> take_expired() {
#ifdef BEAM_RUST_HOST
      return std::unique_ptr<session> {beam_pending_pairings_take_expired(index.get())};
#else
      const auto now = std::chrono::steady_clock::now();
      return take_if([&](const Entry &entry) { return entry.expires <= now; });
#endif
    }

    std::unique_ptr<session> take_moonlight() {
#ifdef BEAM_RUST_HOST
      return std::unique_ptr<session> {beam_pending_pairings_take_moonlight(index.get())};
#else
      return take_if([](const Entry &entry) { return entry.value->moonlight; });
#endif
    }

    std::vector<View> snapshot() const {
#ifdef BEAM_RUST_HOST
      std::vector<View> result(32);
      result.resize(beam_pending_pairings_snapshot(index.get(), result.data(), result.size()));
#else
      const auto now = std::chrono::steady_clock::now();
      std::vector<View> result;
      result.reserve(pending.size());
      for (const auto &[id, entry] : pending) {
        if (entry.expires <= now) continue;
        const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(entry.expires - now);
        result.push_back({entry.value.get(), static_cast<std::uint32_t>(remaining.count())});
      }
#endif
      return result;
    }

    void clear() {
#ifdef BEAM_RUST_HOST
      beam_pending_pairings_clear(index.get());
#else
      pending.clear();
#endif
    }

  private:
#ifdef BEAM_RUST_HOST
    std::unique_ptr<Index, decltype(&beam_pending_pairings_free)> index {
      beam_pending_pairings_new(), beam_pending_pairings_free
    };
#else
    struct Entry {
      std::unique_ptr<session> value;
      std::chrono::steady_clock::time_point expires;
    };

    std::unique_ptr<session> take_if(auto matches) {
      const auto found = std::ranges::find_if(pending, [&](const auto &entry) {
        return matches(entry.second);
      });
      if (found == pending.end()) return nullptr;
      return std::move(pending.extract(found).mapped().value);
    }

    std::unordered_map<std::string, Entry> pending;
#endif
  };
}

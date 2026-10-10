/**
 * @file src/beam/capture_target.h
 * @brief Session-local monitor selection and leased, per-monitor capture ownership.
 */
#pragma once

#include <functional>
#include <cstdint>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace beam::screens {
  /** A channel is a selector within an authenticated device, never a credential. */
  inline bool valid_channel(std::string_view value) {
    if (value.empty() || value.size() > 64) return false;
    for (const auto c : value) {
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return true;
  }

  /** One stream's target. Interrupting its image event leaves other subscribers alive. */
  class capture_target_t {
  public:
    struct selection_t { std::string name; std::uint64_t revision; };
    explicit capture_target_t(std::string name): requested_ {std::move(name)} {}

    selection_t selection() const {
      std::lock_guard lock {mutex_};
      return {requested_, revision_};
    }

    std::string requested() const {
      std::lock_guard lock {mutex_};
      return requested_;
    }

    std::string active() const {
      std::lock_guard lock {mutex_};
      return active_;
    }

    void request(std::string name) {
      std::lock_guard lock {mutex_};
      if (requested_ == name) return;
      requested_ = std::move(name);
      ++revision_;
      if (interrupt_) interrupt_();
    }

    /** Reject a stale subscription if another choice arrived while opening capture. */
    bool bind(const selection_t &selection, std::function<void()> interrupt) {
      std::lock_guard lock {mutex_};
      if (revision_ != selection.revision) return false;
      interrupt_ = std::move(interrupt);
      return true;
    }

    void opened(const std::string &name) {
      std::lock_guard lock {mutex_};
      active_ = name;
    }

    void unbind() {
      std::lock_guard lock {mutex_};
      interrupt_ = {};
      active_.clear();
    }

  private:
    mutable std::mutex mutex_;
    std::string requested_, active_;
    std::uint64_t revision_ = 0;
    std::function<void()> interrupt_;
  };

  /** Same-monitor viewers reuse capture. Last-lease teardown finishes before the
   * next capture of that monitor starts, while unrelated monitors remain available. */
  template<class T>
  class capture_registry_t {
    struct entry_t {
      std::shared_ptr<T> capture;
      std::size_t leases = 0;
      bool closing = false;
    };
    struct state_t {
      std::mutex mutex;
      std::condition_variable changed;
      std::map<std::string, entry_t> captures;
    };
  public:
    template<class Factory>
    std::shared_ptr<T> acquire(const std::string &name, Factory create) {
      const auto state = state_;
      std::unique_lock lock {state->mutex};
      state->changed.wait(lock, [&]() {
        const auto it = state->captures.find(name);
        return it == state->captures.end() || !it->second.closing;
      });
      auto &entry = state->captures[name];
      if (!entry.capture) entry.capture = create();
      if (!entry.capture) return {};
      ++entry.leases;
      // Each acquisition has a lease; copies of that lease share its control block.
      return std::shared_ptr<T>(entry.capture.get(), [state, name](T *) {
        std::unique_lock lock {state->mutex};
        auto &entry = state->captures.at(name);
        if (--entry.leases) return;
        entry.closing = true;
        auto capture = std::move(entry.capture);
        lock.unlock();
        capture.reset(); // Join capture outside the registry lock.
        lock.lock();
        state->captures.erase(name);
        state->changed.notify_all();
      });
    }

  private:
    std::shared_ptr<state_t> state_ = std::make_shared<state_t>();
  };
}

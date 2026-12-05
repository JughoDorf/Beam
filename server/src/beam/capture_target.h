/**
 * @file src/beam/capture_target.h
 * @brief Session-local monitor selection and leased, per-monitor capture ownership.
 */
#pragma once

#include <cstddef>
#include <functional>
#include <cstdint>
#include <condition_variable>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#ifdef BEAM_RUST_HOST
extern "C" {
  void *beam_capture_target_create(const char *, std::size_t);
  void beam_capture_target_free(void *);
  std::uint64_t beam_capture_target_read(const void *, bool, void *, void (*)(void *, const char *, std::size_t) noexcept);
  void beam_capture_target_request(const void *, const char *, std::size_t);
  std::uint64_t beam_capture_target_revision(const void *);
  bool beam_capture_target_bind(const void *, std::uint64_t, void *, void (*)(void *) noexcept, void (*)(void *) noexcept);
  bool beam_capture_target_opened(const void *, std::uint64_t);
  void beam_capture_target_unbind(const void *);

  void *beam_capture_registry_create();
  void beam_capture_registry_free(void *);
  void *beam_capture_registry_acquire(const void *, const char *, std::size_t, void *, void *(*)(void *) noexcept, void (*)(void *) noexcept);
  void beam_capture_registry_release(const void *, const char *, std::size_t);
}
#endif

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
#ifdef BEAM_RUST_HOST
    explicit capture_target_t(const std::string &name):
      target_ {beam_capture_target_create(name.data(), name.size()), beam_capture_target_free} {}

    const void *handle() const noexcept { return target_.get(); }
    selection_t selection() const { return read(false); }
    std::string requested() const { return read(false).name; }
    std::string active() const { return read(true).name; }
    std::uint64_t revision() const { return beam_capture_target_revision(target_.get()); }

    void request(const std::string &name) {
      beam_capture_target_request(target_.get(), name.data(), name.size());
    }

    bool bind(const selection_t &selection, std::function<void()> interrupt) {
      auto *callback = new std::function<void()>(std::move(interrupt));
      return beam_capture_target_bind(target_.get(), selection.revision, callback, [](void *context) noexcept {
        const auto &fn = *static_cast<const std::function<void()> *>(context);
        if (fn) fn();
      }, [](void *context) noexcept {
        delete static_cast<std::function<void()> *>(context);
      });
    }

    bool opened(const selection_t &selection) {
      return beam_capture_target_opened(target_.get(), selection.revision);
    }

    void unbind() { beam_capture_target_unbind(target_.get()); }

  private:
    selection_t read(bool active) const {
      struct read_context {
        std::string name;
        std::exception_ptr error;
      } context;
      const auto revision = beam_capture_target_read(target_.get(), active, &context,
        [](void *opaque, const char *name, std::size_t size) noexcept {
          auto &context = *static_cast<read_context *>(opaque);
          try {
            if (size) context.name.assign(name, size);
          } catch (...) {
            context.error = std::current_exception();
          }
        });
      if (context.error) std::rethrow_exception(context.error);
      return {std::move(context.name), revision};
    }

    std::unique_ptr<void, decltype(&beam_capture_target_free)> target_;
#else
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

    std::uint64_t revision() const {
      std::lock_guard lock {mutex_};
      return revision_;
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

    bool opened(const selection_t &selection) {
      std::lock_guard lock {mutex_};
      if (revision_ != selection.revision) return false;
      active_ = selection.name;
      return true;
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
#endif
  };

  /** Same-monitor viewers reuse capture. Last-lease teardown finishes before the
   * next capture of that monitor starts, while unrelated monitors remain available. */
  template<class T>
  class capture_registry_t {
#ifdef BEAM_RUST_HOST
  public:
    template<class Factory>
    std::shared_ptr<T> acquire(const std::string &name, Factory create) {
      struct open_context {
        Factory &create;
        std::exception_ptr error {};
      } opening {create};
      using holder_t = std::shared_ptr<T>;
      // Build the deleter first. A throwing allocation after acquire must
      // release the reference to the monitor again.
      auto release = [state = state_, name](T *) noexcept {
        beam_capture_registry_release(state.get(), name.data(), name.size());
      };
      const auto holder = static_cast<holder_t *>(beam_capture_registry_acquire(
        state_.get(), name.data(), name.size(), &opening,
        [](void *opaque) noexcept -> void * {
          auto &opening = *static_cast<open_context *>(opaque);
          try {
            auto capture = opening.create();
            if (capture) return new holder_t {std::move(capture)};
          } catch (...) {
            opening.error = std::current_exception();
          }
          return nullptr;
        },
        [](void *opaque) noexcept { delete static_cast<holder_t *>(opaque); }
      ));
      if (opening.error) std::rethrow_exception(opening.error);
      if (!holder) return {};
      return {holder->get(), std::move(release)};
    }

  private:
    std::shared_ptr<void> state_ {beam_capture_registry_create(), beam_capture_registry_free};
#else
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
#endif
  };
}

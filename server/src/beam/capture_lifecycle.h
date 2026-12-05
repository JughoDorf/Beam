#pragma once

#include <chrono>
#include <cstdint>

#ifdef BEAM_RUST_HOST
  #include <memory>

extern "C" {
  void *beam_capture_lifecycle_create();
  void beam_capture_lifecycle_free(void *lifecycle);
  void beam_capture_lifecycle_publish(const void *lifecycle, std::uint8_t phase);
  std::uint8_t beam_capture_lifecycle_phase(const void *lifecycle);
  std::uint8_t beam_capture_lifecycle_wait(const void *lifecycle, std::uint32_t timeout_ms);
}
#else
  #include <atomic>
  #include <condition_variable>
  #include <mutex>
#endif

namespace beam::screens {
  enum class capture_phase : std::uint8_t { opening, ready, reopening, stopped };

  class capture_lifecycle {
  public:
    void publish(capture_phase next) {
#ifdef BEAM_RUST_HOST
      beam_capture_lifecycle_publish(state_.get(), static_cast<std::uint8_t>(next));
#else
      {
        std::lock_guard guard {mutex_};
        phase_.store(next, std::memory_order_release);
      }
      if (next == capture_phase::ready || next == capture_phase::stopped) {
        changed_.notify_all();
      }
#endif
    }

    capture_phase phase() const {
#ifdef BEAM_RUST_HOST
      return static_cast<capture_phase>(beam_capture_lifecycle_phase(state_.get()));
#else
      return phase_.load(std::memory_order_acquire);
#endif
    }

    capture_phase wait(std::chrono::milliseconds timeout) {
#ifdef BEAM_RUST_HOST
      return static_cast<capture_phase>(beam_capture_lifecycle_wait(state_.get(), timeout.count()));
#else
      std::unique_lock guard {mutex_};
      changed_.wait_for(guard, timeout, [this]() {
        const auto current = phase();
        return current == capture_phase::ready || current == capture_phase::stopped;
      });
      return phase();
#endif
    }

  private:
#ifdef BEAM_RUST_HOST
    std::unique_ptr<void, decltype(&beam_capture_lifecycle_free)> state_ {beam_capture_lifecycle_create(), beam_capture_lifecycle_free};
#else
    std::atomic<capture_phase> phase_ {capture_phase::opening};
    std::mutex mutex_;
    std::condition_variable changed_;
#endif
  };
}

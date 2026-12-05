#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

namespace beam::capture_frames {
  struct Mailbox;
  struct Operations {
    void (*copy)(void *, const void *) noexcept;
    void (*take)(void *, void *) noexcept;
    void (*clear)(void *) noexcept;
  };

  extern "C" Mailbox *beam_capture_frames_create(void *slot, const Operations *);
  extern "C" void beam_capture_frames_free(Mailbox *);
  extern "C" void beam_capture_frames_publish(const Mailbox *, const void *frame);
  extern "C" bool beam_capture_frames_receive(const Mailbox *, void *frame, std::int64_t wait_ns);
  extern "C" bool beam_capture_frames_ready(const Mailbox *);
  extern "C" bool beam_capture_frames_running(const Mailbox *);
  extern "C" void beam_capture_frames_discard(const Mailbox *);
  extern "C" void beam_capture_frames_stop(const Mailbox *);

  // The slot stores a native reference to a surface. Rust controls its
  // availability and lifetime. Sending a frame never allocates a new slot.
  template<class Image>
  class latest_frame {
  public:
    using frame_t = std::shared_ptr<Image>;

    latest_frame() = default;
    latest_frame(const latest_frame &) = delete;
    latest_frame &operator=(const latest_frame &) = delete;

    void raise(const frame_t &frame) { beam_capture_frames_publish(mailbox_.get(), &frame); }
    frame_t pop(std::chrono::nanoseconds timeout) {
      frame_t frame;
      beam_capture_frames_receive(mailbox_.get(), &frame, timeout.count());
      return frame;
    }

    bool peek() const { return beam_capture_frames_ready(mailbox_.get()); }
    bool running() const { return beam_capture_frames_running(mailbox_.get()); }
    void discard() { beam_capture_frames_discard(mailbox_.get()); }
    void stop() { beam_capture_frames_stop(mailbox_.get()); }

  private:
    static constexpr Operations callbacks {
      .copy = [](void *slot, const void *frame) noexcept {
        *static_cast<frame_t *>(slot) = *static_cast<const frame_t *>(frame);
      },
      .take = [](void *slot, void *frame) noexcept {
        *static_cast<frame_t *>(frame) = std::move(*static_cast<frame_t *>(slot));
      },
      .clear = [](void *slot) noexcept { static_cast<frame_t *>(slot)->reset(); },
    };

    frame_t slot_;
    std::unique_ptr<Mailbox, decltype(&beam_capture_frames_free)> mailbox_ {
      beam_capture_frames_create(&slot_, &callbacks), beam_capture_frames_free
    };
  };
}

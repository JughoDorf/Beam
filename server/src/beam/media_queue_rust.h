#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

struct beam_media_queue;

struct beam_media_packet {
  std::uintptr_t owner;
  std::uintptr_t data;
  std::size_t length;
};

extern "C" {
  using beam_media_release = void (*)(void *) noexcept;
  beam_media_queue *beam_media_queue_create(beam_media_release);
  beam_media_queue *beam_video_queue_create(beam_media_release);
  void beam_media_queue_free(beam_media_queue *);
  void beam_media_queue_push(beam_media_queue *, std::uintptr_t owner, std::uintptr_t data, std::size_t length);
  bool beam_media_queue_pop(beam_media_queue *, beam_media_packet *packet);
  void beam_media_queue_complete(beam_media_queue *);
  void beam_media_queue_retire(beam_media_queue *, std::uintptr_t owner);
  void beam_media_queue_stop(beam_media_queue *);
}

namespace beam {
  class media_queue {
  public:
    explicit media_queue(beam_media_release release, bool video = false):
        release {release}, storage {video ? beam_video_queue_create(release) : beam_media_queue_create(release), beam_media_queue_free} {}

    class lease {
    public:
      explicit lease(media_queue &queue) {
        if (beam_media_queue_pop(queue.storage.get(), &packet)) {
          source = &queue;
        }
      }
      lease(const lease &) = delete;
      lease &operator=(const lease &) = delete;

      ~lease() {
        if (source) {
          source->release(data());
          beam_media_queue_complete(source->storage.get());
        }
      }

      explicit operator bool() const { return source != nullptr; }
      void *owner() const { return reinterpret_cast<void *>(packet.owner); }
      void *data() const { return reinterpret_cast<void *>(packet.data); }
      std::size_t size() const { return packet.length; }

    private:
      media_queue *source = nullptr;
      beam_media_packet packet {};
    };

    // The release callback owns data from this point, including rejected packets.
    void push(void *owner, void *data, std::size_t length = 0) {
      beam_media_queue_push(storage.get(), reinterpret_cast<std::uintptr_t>(owner), reinterpret_cast<std::uintptr_t>(data), length);
    }

    lease pop() { return lease {*this}; }

    void retire(void *owner) {
      beam_media_queue_retire(storage.get(), reinterpret_cast<std::uintptr_t>(owner));
    }

    void stop() { beam_media_queue_stop(storage.get()); }

  private:
    beam_media_release release;
    std::unique_ptr<beam_media_queue, decltype(&beam_media_queue_free)> storage;
  };
}  // namespace beam

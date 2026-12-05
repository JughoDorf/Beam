/**
 * @file src/beam/encoder_capabilities.h
 * @brief Publish complete encoder capabilities without making discovery wait for a probe.
 */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace beam::encoder_capabilities {
  enum class backend_e : std::uint8_t { unknown, software, nvenc, quicksync, amf, hardware };

  /**
   * @brief Capabilities advertised by the last completed encoder probe.
   *
   * Modes use the existing values: automatic (0), unavailable (1), SDR (2), HDR (3).
   * Initial values match the existing metadata before the first successful probe.
   */
  struct snapshot_t {
    int hevc_mode {};
    int av1_mode {};
    bool ref_frames_invalidation {};
    std::array<bool, 3> yuv444_for_codec {true, true, true};
    bool independent_displays {};
    backend_e backend = backend_e::unknown;

    bool operator==(const snapshot_t &) const = default;
  };

  /**
   * @brief Separate advertised channel support from the encoder selected for a new stream.
   *
   * An early probe can fail and leave no encoder selected. The previous advertisement
   * still permits a launch to reach its normal, authorized recovery probe. Only the
   * resulting actual encoder may authorize independent capture before RTSP is raised.
   */
  class independent_launch_t {
  public:
    independent_launch_t(bool requested, bool channel_valid, const snapshot_t &advertised):
        requested_ {requested}, supported_ {channel_valid && advertised.independent_displays} {}

    bool preflight_allowed() const {
      return !requested_ || supported_;
    }

    bool stream_allowed(bool actual_parallel) const {
      return preflight_allowed() && (!requested_ || actual_parallel);
    }

  private:
    bool requested_;
    bool supported_;
  };

  /**
   * @brief A single atomic word holds every field, so readers never see a partial probe.
   *
   * The probe owner publishes once on success and leaves the previous snapshot on failure.
   * Readers use only this word, never the encoder pointer or mutable probing globals.
   * No lock or hardware call is needed on the discovery and application-list paths.
   */
  class publication_t {
  public:
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

    explicit publication_t(const snapshot_t &initial = {}): bits_ {pack(initial)} {}

    /// Return one consistent snapshot; no other data is synchronized by this atomic.
    snapshot_t load() const {
      return unpack(bits_.load(std::memory_order_relaxed));
    }

    /// Call under the encoder-probe lock, after the complete probe returned.
    void publish_after_probe(int result, const snapshot_t &candidate) {
      if (result == 0) {
        bits_.store(pack(candidate), std::memory_order_relaxed);
      }
    }

  private:
    static constexpr std::uint32_t pack(const snapshot_t &value) {
      return (std::uint32_t(value.hevc_mode) & 3u) |
             ((std::uint32_t(value.av1_mode) & 3u) << 2) |
             (std::uint32_t(value.ref_frames_invalidation) << 4) |
             (std::uint32_t(value.yuv444_for_codec[0]) << 5) |
             (std::uint32_t(value.yuv444_for_codec[1]) << 6) |
             (std::uint32_t(value.yuv444_for_codec[2]) << 7) |
             (std::uint32_t(value.independent_displays) << 8) |
             (std::uint32_t(value.backend) << 9);
    }

    static constexpr snapshot_t unpack(std::uint32_t bits) {
      return {int(bits & 3u), int((bits >> 2) & 3u), bool(bits & (1u << 4)),
              {bool(bits & (1u << 5)), bool(bits & (1u << 6)), bool(bits & (1u << 7))},
              bool(bits & (1u << 8)), static_cast<backend_e>((bits >> 9) & 7u)};
    }

    std::atomic<std::uint32_t> bits_;
  };
}  // namespace beam::encoder_capabilities

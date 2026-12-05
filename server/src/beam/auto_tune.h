#pragma once

#include <cstdint>
#include <cstddef>

namespace beam::auto_tune {
  struct cpu_t {
    std::uint32_t logical, physical;
  };

  struct profile_t {
    std::int32_t width, height, fps, budget_kbps;
  };

  struct smoke_sample_t {
    std::uint32_t backend, codec, frames, worst_us;
  };

  struct selection_t {
    std::uint32_t backend, preferred_codec, codec_mask;
    std::int32_t bitrate_kbps;
  };

  struct profiles_t {
    cpu_t cpu;
    std::int32_t software_fps_720p, software_fps_1080p;
    profile_t balanced, weak_link;
  };
}

extern "C" {
  beam::auto_tune::selection_t beam_auto_tune_select(const beam::auto_tune::smoke_sample_t *samples,
    std::size_t count, std::uint32_t display_hz, std::int32_t limit_kbps);
  beam::auto_tune::profiles_t beam_auto_tune_profiles(bool software, std::int32_t max_kbps);
  std::int32_t beam_auto_tune_software_fps(std::int32_t width, std::int32_t height);
}

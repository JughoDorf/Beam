/** @file ABI for Rust process and endpoint monitoring. */
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include "src/beam/audio_exclusion.h"

extern "C" {
  struct beam_audio_text {
    const char *data;
    std::size_t size;
  };

  struct beam_audio_watch;
  beam_audio_watch *beam_audio_watch_start(beam_audio_text app);
  bool beam_audio_watch_read(const beam_audio_watch *, std::uint32_t *generation, beam::audio_exclusion::choice *);
  void beam_audio_watch_close(beam_audio_watch *);

  struct beam_audio_route_watch;
  beam_audio_route_watch *beam_audio_route_start(beam_audio_text app, beam_audio_text device);
  std::uint32_t beam_audio_route_read(const beam_audio_route_watch *);
  void beam_audio_route_close(beam_audio_route_watch *);
  std::uint32_t beam_audio_route_inspect(beam_audio_text app, beam_audio_text device);

  using beam_audio_visit_device = void (*)(void *, const char *, std::size_t, const char *, std::size_t, bool);
  using beam_audio_visit_app = void (*)(void *, const char *, std::size_t, bool);
  void beam_audio_list_devices(beam_audio_visit_device, void *);
  void beam_audio_list_apps(beam_audio_visit_app, void *);
}

inline beam_audio_text audio_text(std::string_view text) {
  return {text.data(), text.size()};
}

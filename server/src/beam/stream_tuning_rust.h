#pragma once

#include <cstdint>

extern "C" {
  struct beam_stream_tuning;
  beam_stream_tuning *beam_stream_tuning_create(bool (*)() noexcept, void (*)() noexcept, void (*)(std::uint32_t) noexcept);
  void beam_stream_tuning_notify(const beam_stream_tuning *, bool frame_sent);
  void beam_stream_tuning_free(beam_stream_tuning *);
}

namespace platf {
  void prepare_stream_tuning();
  void finish_stream_tuning();
  void stream_tuning_frame_sent() noexcept;
}

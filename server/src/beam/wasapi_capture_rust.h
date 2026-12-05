#pragma once

#include <cstddef>
#include <cstdint>
#include <audioclient.h>
#include <mmdeviceapi.h>

struct beam_wasapi_open_report {
  HRESULT code;
  std::uint32_t mix_rate;
  std::uint32_t mix_bits;
};

struct beam_wasapi_sample_report {
  HRESULT code;
  std::uint32_t discarded_frames;
  std::uint32_t discontinuities;
};

extern "C" {
  void *beam_wasapi_open(IMMDevice *, WAVEFORMATEXTENSIBLE *, std::uint32_t, beam_wasapi_open_report *);
  HRESULT beam_wasapi_start(void *);
  int beam_wasapi_sample(void *, float *, std::size_t, beam_wasapi_sample_report *);
  void beam_wasapi_close(void *);
}

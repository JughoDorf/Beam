#pragma once

#include <cstdint>
#include <d3d11.h>
#include <dxgi.h>

struct beam_wgc_open_result {
  HRESULT status;
  HRESULT border;
  HRESULT interval;
  std::uint32_t device_us;
  std::uint32_t output_us;
  std::uint32_t factory_us;
  std::uint32_t monitor_us;
  std::uint32_t size_us;
  std::uint32_t resources_us;
  std::uint32_t callbacks_us;
  std::uint32_t border_us;
  std::uint32_t interval_us;
  std::uint32_t start_us;
  std::uint32_t total_us;
  std::uint32_t target_reused;
  std::uint32_t target_retry;
};
static_assert(sizeof(beam_wgc_open_result) == 64);

enum class beam_wgc_failure_stage : std::uint32_t { target_closed = 1, frame_pool, size_changed, read_frame };

struct beam_wgc_frame_failure {
  HRESULT code;
  beam_wgc_failure_stage stage;
};
static_assert(sizeof(beam_wgc_frame_failure) == 8);

extern "C" {
  void *beam_wgc_open(IDXGIOutput *, IUnknown *, DXGI_FORMAT, int, beam_wgc_open_result *);
  int beam_wgc_next(void *, std::uint32_t, ID3D11Texture2D **, std::uint64_t *, beam_wgc_frame_failure *);
  void beam_wgc_release(void *);
  HRESULT beam_wgc_cursor(void *, bool);
  void beam_wgc_close(void *);
}

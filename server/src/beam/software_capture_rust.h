#pragma once

#include <cstddef>
#include <cstdint>
#include <d3d11.h>

struct AVBufferRef;
struct beam_software_frame;

struct beam_software_frame_view {
  std::uint8_t *data;
  std::int32_t stride;
};

static_assert(sizeof(void *) != 8 || sizeof(beam_software_frame_view) == 16);

extern "C" {
  using beam_software_release_buffer = void (*)(void *, std::uint8_t *);
  using beam_software_create_buffer = AVBufferRef *(*)(std::uint8_t *, std::size_t, beam_software_release_buffer, void *, int);

  beam_software_frame *beam_software_frame_new();
  void beam_software_frame_free(beam_software_frame *);
  std::uint8_t *beam_software_frame_prepare(beam_software_frame *, std::size_t);
  AVBufferRef *beam_software_frame_share(const beam_software_frame *, const std::uint8_t *, std::size_t, beam_software_create_buffer, int);
  HRESULT beam_software_staging_create(ID3D11Device *, UINT, UINT, DXGI_FORMAT, ID3D11Texture2D **);
  HRESULT beam_software_readback(ID3D11DeviceContext *, ID3D11Texture2D *, beam_software_frame *, std::int32_t, std::int32_t, std::int32_t, beam_software_frame_view *);
}

namespace platf {
  struct img_t;

  namespace dxgi {
    AVBufferRef *share_capture_pixels(const img_t &) noexcept;
  }
}

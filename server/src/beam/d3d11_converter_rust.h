#pragma once

#include <cstdint>
#include <d3d11.h>

struct beam_d3d11_conversion_shaders {
  ID3D11VertexShader *vertex;
  ID3D11PixelShader *pixel;
  ID3D11PixelShader *pixel_fp16;
};

struct beam_d3d11_conversion_output {
  ID3D11Texture2D *texture;
  beam_d3d11_conversion_shaders y_or_yuv;
  beam_d3d11_conversion_shaders uv;
  DXGI_FORMAT format;
  std::int32_t source_width;
  std::int32_t source_height;
  std::int32_t width;
  std::int32_t height;
  std::int32_t rotation;
};

static_assert(sizeof(void *) != 8 || sizeof(beam_d3d11_conversion_output) == 80);

extern "C" {
  void *beam_d3d11_converter_create(ID3D11DeviceContext *, const beam_d3d11_conversion_output *, HRESULT *);
  void beam_d3d11_converter_free(void *);
  void *beam_d3d11_converter_open_image(void *, HANDLE, HRESULT *);
  void beam_d3d11_converter_free_image(void *);
  HRESULT beam_d3d11_converter_draw(void *, const void *, DXGI_FORMAT);
}

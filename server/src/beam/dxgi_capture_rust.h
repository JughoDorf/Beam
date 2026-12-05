#pragma once

#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <dxgi1_5.h>

enum class beam_dxgi_status : std::uint32_t { ok, reopen, timeout, error };
enum class beam_dxgi_open_path : std::uint32_t { query_output, legacy, modern, no_formats };

struct beam_dxgi_frame_result {
  beam_dxgi_status status;
  HRESULT acquire;
  HRESULT release;
};

struct beam_dxgi_open_result {
  beam_dxgi_open_path path;
  HRESULT code;
};

struct beam_dxgi_selected_output {
  IDXGIAdapter1 *adapter;
  IDXGIOutput *output;
  ID3D11Device *device;
  ID3D11DeviceContext *context;
  D3D_FEATURE_LEVEL level;
  DXGI_OUTPUT_DESC desc;
};
static_assert(sizeof(void *) != 8 || offsetof(beam_dxgi_selected_output, desc) == 40);

extern "C" {
  HRESULT beam_dxgi_select_output(IDXGIFactory1 *, const wchar_t *, std::size_t, const wchar_t *, std::size_t,
                                  std::uint32_t, void (*)() noexcept, beam_dxgi_selected_output *);
  void *beam_dxgi_open(IDXGIOutput *, IUnknown *, const DXGI_FORMAT *, std::uint32_t, void (*)() noexcept, DXGI_OUTDUPL_DESC *, beam_dxgi_open_result *);
  beam_dxgi_open_result beam_dxgi_probe(IDXGIOutput *, IUnknown *, void (*)() noexcept);
  beam_dxgi_frame_result beam_dxgi_next(void *, std::uint32_t, DXGI_OUTDUPL_FRAME_INFO *, IDXGIResource **);
  HRESULT beam_dxgi_cursor(void *, std::uint32_t, void *, UINT *, DXGI_OUTDUPL_POINTER_SHAPE_INFO *);
  beam_dxgi_frame_result beam_dxgi_release_frame(void *);
  void beam_dxgi_close(void *);
}

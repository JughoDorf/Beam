// Manual GPU probe. Synthetic NV12 input only: no desktop, network, input, audio,
// profiles, display changes, or installed service. Link the production NVENC objects.
#include "src/nvenc/nvenc_d3d11_native.h"
#include "src/config.h"
#include "nvenc_refresh_pattern.h"
#include <dxgi1_2.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace nvenc_probe;
// Only the logger reads this global. Never load the application's configuration.
namespace config { sunshine_t sunshine {}; }
static void check(bool ok,const char *message) {
  if (!ok) { std::fprintf(stderr,"FAIL: %s\n",message); std::exit(1); }
}
int main(int argc,char **argv) {
  check(argc==4,"usage: nvenc-refresh-live codec[0..2] enabled[0|1] owned-packets-file");
  config::sunshine.min_log_level=2;
  FILE *packets=std::fopen(argv[3],"wb");check(packets!=nullptr,"packet output file");
  const int format=std::atoi(argv[1]);const bool refresh=std::atoi(argv[2])!=0;
  check(format>=0 && format<=2,"invalid codec");
  auto logs=logging::init(2,"");
  IDXGIFactory1 *factory=nullptr;
  check(SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),reinterpret_cast<void **>(&factory))),"DXGI factory");
  IDXGIAdapter1 *adapter=nullptr;
  for (UINT i=0;;++i) {
    IDXGIAdapter1 *candidate=nullptr;
    if (factory->EnumAdapters1(i,&candidate)==DXGI_ERROR_NOT_FOUND) break;
    DXGI_ADAPTER_DESC1 desc {};candidate->GetDesc1(&desc);
    if (desc.VendorId==0x10de) { adapter=candidate;break; }
    candidate->Release();
  }
  check(adapter!=nullptr,"no NVIDIA adapter (hardware test unavailable)");
  ID3D11Device *device=nullptr;ID3D11DeviceContext *context=nullptr;D3D_FEATURE_LEVEL level;
  check(SUCCEEDED(D3D11CreateDevice(adapter,D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&context)),"D3D11 device");
  {
    nvenc::nvenc_d3d11_native encoder(device);
    nvenc::nvenc_config settings;settings.intra_refresh=refresh;
    video::config_t config {};
    config.width=width;config.height=height;config.framerate=config.encodingFramerate=60;
    config.bitrate=14000;config.slicesPerFrame=1;config.videoFormat=format;
    nvenc::nvenc_colorspace_t color {NV_ENC_VUI_COLOR_PRIMARIES_BT709,NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709,NV_ENC_VUI_MATRIX_COEFFS_BT709,false};
    check(encoder.create_encoder(settings,config,color,NV_ENC_BUFFER_FORMAT_NV12),"production encoder initialization");
    std::vector<unsigned char> pixels(width*height*3/2);
    std::vector<size_t> sizes;int idrs=0;
    bool rfi=false;
    for (int i=0;i<frames;++i) {
      for (int y=0;y<height;++y) for (int x=0;x<width;++x) pixels[y*width+x]=luma(x,y,i);
      std::fill(pixels.begin()+width*height,pixels.end(),128);
      context->UpdateSubresource(encoder.get_input_texture(),0,nullptr,pixels.data(),width,width*height*3/2);
      if (i==80 || i==160) check(encoder.set_network_bitrate(i==80?10000:14000),"live bitrate reconfiguration");
      if (i==180) rfi=encoder.invalidate_ref_frames(179,179);
      const bool force=i==0 || i==120 || (i==180 && !rfi);
      auto frame=encoder.encode_frame(i,force);
      check(!frame.data.empty() && frame.frame_index==static_cast<unsigned>(i),"encoded frame/sequence");
      const uint32_t header[2]={static_cast<uint32_t>(i),static_cast<uint32_t>(frame.data.size())};
      check(std::fwrite(header,sizeof(header),1,packets)==1 && std::fwrite(frame.data.data(),frame.data.size(),1,packets)==1,"packet output write");
      if (force) check(frame.idr,"forced startup/recovery IDR must be honored");
      if (i==180 && rfi) check(frame.after_ref_frame_invalidation,"RFI marker must be preserved");
      if(frame.idr)++idrs;
      sizes.push_back(frame.data.size());
    }
    uint64_t bytes=0;for(auto size:sizes)bytes+=size;
    auto sorted=sizes;std::sort(sorted.begin(),sorted.end());
    std::printf("RESULT {\"codec\":%d,\"intra_refresh\":%s,\"frames\":%d,\"bytes\":%llu,\"p50_bytes\":%llu,\"p95_bytes\":%llu,\"max_bytes\":%llu,\"forced_idr_120_bytes\":%llu,\"idrs\":%d,\"rfi\":%s}\n",
      format,refresh?"true":"false",frames,static_cast<unsigned long long>(bytes),
      static_cast<unsigned long long>(sorted[sorted.size()/2]),static_cast<unsigned long long>(sorted[sorted.size()*95/100]),
      static_cast<unsigned long long>(sorted.back()),static_cast<unsigned long long>(sizes[120]),idrs,rfi?"true":"false");
  }
  check(std::fclose(packets)==0,"packet output close");
  context->Release();device->Release();adapter->Release();factory->Release();
}

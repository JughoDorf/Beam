// Decode the owned probe's packet file with the Windows client's FFmpeg build.
// Server FFmpeg is encoder-only. No captured pixels, remote session, or network.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
}
#include "nvenc_refresh_pattern.h"
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
using namespace nvenc_probe;
static void check(bool ok,const char *why) {
  if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}
}
int main(int argc,char **argv) {
  check(argc==3,"usage: nvenc-refresh-decode codec[0..2] owned-packets-file");
  const int format=std::atoi(argv[1]);check(format>=0 && format<=2,"codec");
  const AVCodecID id=format==0?AV_CODEC_ID_H264:format==1?AV_CODEC_ID_HEVC:AV_CODEC_ID_AV1;
  const auto *decoder=avcodec_find_decoder(id);check(decoder!=nullptr,"client software decoder unavailable");
  auto *context=avcodec_alloc_context3(decoder);check(context!=nullptr,"decoder allocation");
  context->thread_count=1;context->flags|=AV_CODEC_FLAG_LOW_DELAY;
  check(avcodec_open2(context,decoder,nullptr)>=0,"decoder initialization");
  FILE *input=std::fopen(argv[2],"rb");check(input!=nullptr,"owned packet file");
  AVPacket *packet=av_packet_alloc();AVFrame *frame=av_frame_alloc();
  int count=0;uint64_t pixels=0;long double error=0;
  const auto collect=[&] {
    int result;
    while((result=avcodec_receive_frame(context,frame))>=0) {
      check(frame->width==width && frame->height==height && frame->pts==count,"decoded identity/geometry/order");
      check(frame->format==AV_PIX_FMT_YUV420P || frame->format==AV_PIX_FMT_NV12,"8-bit 4:2:0 output");
      for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
        const int delta=int(frame->data[0][y*frame->linesize[0]+x])-luma(x,y,count);
        error+=delta*delta;++pixels;
      }
      ++count;av_frame_unref(frame);
    }
    check(result==AVERROR(EAGAIN) || result==AVERROR_EOF,"decoder error");
  };
  for(int i=0;i<frames;++i) {
    uint32_t header[2];check(std::fread(header,sizeof(header),1,input)==1,"packet header");
    check(header[0]==unsigned(i) && header[1]>0 && header[1]<=8*1024*1024,"packet bounds/order");
    check(av_new_packet(packet,int(header[1]))>=0,"packet allocation");
    check(std::fread(packet->data,header[1],1,input)==1,"packet payload");
    packet->pts=packet->dts=i;
    check(avcodec_send_packet(context,packet)>=0,"send packet");av_packet_unref(packet);collect();
  }
  check(std::fgetc(input)==EOF,"no extra packet data");std::fclose(input);
  check(avcodec_send_packet(context,nullptr)>=0,"flush decoder");collect();
  check(count==frames && pixels>0 && error>0,"all frames decoded and compared");
  const double psnr=static_cast<double>(10*std::log10(255.0L*255*pixels/error));
  std::printf("DECODE {\"decoded\":%d,\"luma_psnr_db\":%.4f}\n",count,psnr);
  av_frame_free(&frame);av_packet_free(&packet);avcodec_free_context(&context);
}

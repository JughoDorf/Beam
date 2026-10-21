#pragma once
namespace nvenc_probe {
  inline constexpr int width=1920, height=1080, frames=240;
  inline unsigned char luma(int x,int y,int frame) {
    // Reproducible scrolling detail and a moving panel, not a static desktop.
    const int sx=(x+frame*3)%width, sy=(y+frame)%height;
    const bool panel=((x-frame*7+width*4)%width)<320 && y>270 && y<810;
    return static_cast<unsigned char>(16+((sx/4*13+sy/4*7+(sx/64^sy/64)*19+(panel?75:0))%220));
  }
}

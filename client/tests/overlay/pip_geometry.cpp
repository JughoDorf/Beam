#include "../../app/streaming/pipgeometry.h"
#include <cassert>
#include <iostream>

using namespace BeamPipGeometry;
void inside(Box box, int w, int h)
{
    assert(box.x >= 0 && box.y >= 0 && box.w > 0 && box.h > 0);
    assert(box.x+box.w <= w && box.y+box.h <= h);
}
int main()
{
    for (int w : {1, 64, 180, 320, 640, 900, 1920, 3840})
        for (int h : {1, 64, 120, 240, 480, 1080, 2160})
            for (int scale : {100, 150, 200, 300}) {
                auto box = initial(w, h, scale); inside(box, w, h);
                const int minimumWidth = 180*scale/100;
                for (int corner = 0; corner < 4; ++corner) {
                    const auto which = static_cast<Corner>(corner);
                    const auto anchored = dock(box, which, w, h, minimumWidth, 16*scale/100);
                    inside(anchored, w, h);
                    for (int dx : {-10000, -30, 0, 30, 10000})
                        for (int dy : {-10000, -30, 0, 30, 10000}) {
                            auto resized = resizeCorner(anchored, which, dx, dy, w, h, minimumWidth);
                            inside(resized, w, h);
                            assert((left(which) ? resized.x+resized.w : resized.x)
                                == (left(which) ? anchored.x+anchored.w : anchored.x));
                            assert((top(which) ? resized.y+resized.h : resized.y)
                                == (top(which) ? anchored.y+anchored.h : anchored.y));
                        }
                    inside(dock(anchored, which, 64, 64, minimumWidth, 16), 64, 64);
                }
            }
    auto b = initial(900, 600);
    assert(b.w == 360 && b.h == 202 && b.x == 524 && b.y == 16);
    assert(nearest({10, 10, 180, 129}, 900, 600) == Corner::TopLeft);
    assert(nearest({650, 400, 180, 129}, 900, 600) == Corner::BottomRight);
    for (int corner = 0; corner < 4; ++corner) {
        const auto which = static_cast<Corner>(corner);
        auto resized = resizeCorner({250, 180, 240, 135}, which,
            left(which) ? -40 : 40, top(which) ? -22 : 22, 900, 600, 180);
        assert(resized.w == 280 && resized.h == 157); // 16:9 video.
        assert(cornerAt(left(which) ? 5 : 355, top(which) ? 5 : 225, 360, 230, 16) == corner);
    }
    assert(cornerAt(180, 5, 360, 230, 16) == -1);
    assert(cornerAt(355, 115, 360, 230, 16) == -1);
    assert(cornerAt(180, 225, 360, 230, 16) == -1);
    assert(cornerAt(5, 115, 360, 230, 16) == -1);
    assert(!outsideSession(-12, 300, 900, 600, 16));
    assert(outsideSession(-24, 300, 900, 600, 16));
    assert(outsideSession(924, 300, 900, 600, 16));
    assert(outsideSession(450, -24, 900, 600, 16));
    assert(outsideSession(450, 624, 900, 600, 16));
    std::cout << "PiP geometry: four anchors/corner handles, fixed opposite corner, aspect ratio, small windows and 100-300% DPI PASS\n";
}

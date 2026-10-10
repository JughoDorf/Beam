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
                for (int dx : {-10000, -30, 0, 30, 10000})
                    for (int dy : {-10000, -30, 0, 30, 10000}) {
                        inside(move(box, dx, dy, w, h), w, h);
                        inside(resize(box, dx, dy, w, h), w, h);
                    }
                inside(constrain(box, 64, 64), 64, 64); // Main window shrinks during a drag.
            }
    auto b = initial(900, 600);
    assert(b.w == 360 && b.h == 238);
    auto moved = move(b, -50, 80, 900, 600);
    assert(moved.x == b.x-50 && moved.y == b.y+80);
    auto enlarged = resize(moved, 10000, 10000, 900, 600);
    assert(enlarged.x == moved.x && enlarged.y == moved.y); // Opposite corner stays fixed.
    std::cout << "PiP geometry: bounded drag/resize, small windows and 100-300% DPI PASS\n";
}

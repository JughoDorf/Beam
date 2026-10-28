#include "../../app/streaming/beamdrawinggeometry.h"
#include <cassert>
#include <iostream>
int main() {
    using BeamDrawingGeometry::normalize;
    const auto wide = normalize(640,360,1280,720,1280,720,1920,1200,false);
    assert(wide && wide->x==5000 && wide->y==5000);
    assert(!normalize(63,360,1280,720,1280,720,1920,1200,false));
    assert(normalize(64,360,1280,720,1280,720,1920,1200,false)->x==0);
    assert(!normalize(1920,600,1920,1200,1920,1080,1920,1080,false));
    assert(!normalize(100,59,1920,1200,1920,1080,1920,1080,false));
    assert(normalize(960,600,1920,1200,1920,1080,1920,1080,false)->y==5000);
    const auto stretched = normalize(500,500,1000,1000,1280,720,1920,1200,true);
    assert(stretched && stretched->x==5000 && stretched->y==5000);
    assert(!normalize(0,500,1000,1000,1280,720,1920,1200,true));
    assert(!normalize(0,0,0,0,0,0,0,0,false));
    std::cout << "PASS: drawing coordinates, window and encoder padding, stretch and invalid sizes\n";
}

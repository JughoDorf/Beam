// Beam launcher: corner attachment, margin and window-adaptive size.
//   cl /nologo /std:c++17 /EHsc /W4 /Iclient\tests\overlay\sdl_stub client\tests\overlay\launcher_anchor.cpp
#include "../../app/streaming/beamoverlaydrag.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main()
{
    // Size follows the window's short side: 720p ~32, 1080p ~49, large windows 64 points.
    assert(BeamOverlayDrag::launcherSize(1.0f, 1280, 720) == 32);
    assert(BeamOverlayDrag::launcherSize(1.0f, 1920, 1080) == 49);
    assert(BeamOverlayDrag::launcherSize(1.0f, 3840, 2160) == 64);
    assert(BeamOverlayDrag::launcherSize(1.5f, 3840, 2160) == 96);   // 1440 points * 4.5% = 64.8 -> 64 points
    assert(BeamOverlayDrag::launcherSize(2.0f, 1920, 1080) == 64);   // 540 points -> minimum 32 points
    assert(BeamOverlayDrag::launcherSize(1.0f, 90, 60) == 20);       // never more than a third of a tiny window

    for (int w : {64, 320, 1280, 1920, 3840})
        for (int h : {64, 240, 720, 1080, 2160})
            for (float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
                const int size = BeamOverlayDrag::launcherSize(scale, w, h);
                assert(size >= 1 && size <= SDL_min(w, h));
                for (int corner = 0; corner < 4; ++corner) {
                    BeamOverlayDrag drag;
                    drag.corner = static_cast<BeamOverlayDrag::Corner>(corner);
                    drag.anchor(w, h, size);
                    assert(drag.position.x >= 0 && drag.position.y >= 0);
                    assert(drag.position.x + size <= w && drag.position.y + size <= h);
                    // A drag released near any corner snaps to that corner, with the margin.
                    drag.position = {(corner & 1) ? w - size : 0, (corner & 2) ? h - size : 0};
                    drag.snap(w, h, size);
                    assert(drag.corner == corner);
                    if (w > 6 * size && h > 6 * size) {
                        const int gap = BeamOverlayDrag::margin(size);
                        assert(drag.position.x == ((corner & 1) ? w - size - gap : gap));
                        assert(drag.position.y == ((corner & 2) ? h - size - gap : gap));
                    }
                }
            }

    // Window resize keeps the corner: bottom-right stays bottom-right.
    BeamOverlayDrag drag;
    drag.position = {1800, 1000};
    drag.snap(1920, 1080, 49);
    assert(drag.corner == BeamOverlayDrag::BottomRight);
    drag.anchor(1280, 720, BeamOverlayDrag::launcherSize(1.0f, 1280, 720));
    assert(drag.position.x == 1280 - 32 - 16 && drag.position.y == 720 - 32 - 16);
    assert(BeamOverlayDrag::margin(49) == 24 && BeamOverlayDrag::margin(20) == 12);
    std::puts("PASS: Beam launcher corners, margins and window-adaptive size");
}

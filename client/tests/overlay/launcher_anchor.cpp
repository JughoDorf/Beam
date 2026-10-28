// Beam launcher: corner attachment, margin and window-adaptive size.
//   cl /nologo /std:c++17 /EHsc /W4 /Iclient\tests\overlay\sdl_stub client\tests\overlay\launcher_anchor.cpp
#include "../../app/streaming/beamoverlaydrag.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main()
{
    // Size follows the window's short side: 720p ~40, 1080p ~59, large windows 72 points.
    assert(BeamOverlayDrag::launcherSize(1.0f, 1280, 720) == 40);
    assert(BeamOverlayDrag::launcherSize(1.0f, 1920, 1080) == 59);
    assert(BeamOverlayDrag::launcherSize(1.0f, 3840, 2160) == 72);
    assert(BeamOverlayDrag::launcherSize(1.5f, 3840, 2160) == 108);  // 1440 points * 5.5% = 79.2 -> 72 points
    assert(BeamOverlayDrag::launcherSize(2.0f, 1920, 1080) == 72);   // 540 points -> minimum 36 points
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
    drag.snap(1920, 1080, 59);
    assert(drag.corner == BeamOverlayDrag::BottomRight);
    drag.anchor(1280, 720, BeamOverlayDrag::launcherSize(1.0f, 1280, 720));
    assert(drag.position.x == 1280 - 40 - 40 && drag.position.y == 720 - 40 - 40);
    assert(BeamOverlayDrag::margin(59) == 59 && BeamOverlayDrag::margin(12) == 16);
    std::puts("PASS: Beam launcher corners, margins and window-adaptive size");
}

// Compact Beam panel geometry: the panel, its buttons and popups stay inside the video window.
//   cl /nologo /utf-8 /std:c++17 /EHsc /W4 client\tests\overlay\compact_layout.cpp
#include "../../app/streaming/beamcompactlayout.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

using BeamCompactLayout::Rect;

static bool inside(const Rect& r, int width, int height)
{
    return r.w > 0 && r.h > 0 && r.x >= 0 && r.y >= 0 && r.x + r.w <= width && r.y + r.h <= height;
}

static bool within(const Rect& inner, const Rect& outer)
{
    return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w && inner.y + inner.h <= outer.y + outer.h;
}

int main()
{
    int layouts = 0;
    for (int width : {64, 200, 480, 1280, 1920, 3840})
        for (int height : {64, 120, 360, 720, 1080, 2160})
            for (float scale : {1.0f, 1.25f, 1.5f, 2.0f, 3.0f})
                for (int count : {1, 4, 9, 16})
                    for (int x : {-500, 0, width / 2, width + 500})
                        for (int y : {-500, 0, height / 2, height + 500}) {
                            const auto bar = BeamCompactLayout::toolbar(scale, width, height, count, x, y);
                            assert(int(bar.buttons.size()) == count);
                            assert(bar.scale > 0 && bar.scale <= scale);
                            assert(inside(bar.body, width, height));
                            assert(within(bar.grip, bar.body) && within(bar.pin, bar.body));
                            for (size_t i = 0; i < bar.buttons.size(); ++i) {
                                assert(within(bar.buttons[i], bar.body));
                                if (i) assert(bar.buttons[i].x >= bar.buttons[i - 1].x + bar.buttons[i - 1].w);
                            }
                            assert(bar.buttons.back().x + bar.buttons.back().w <= bar.pin.x);
                            for (int owner : {0, count - 1}) {
                                const Rect popup = BeamCompactLayout::popup(bar, owner, width, height, 282, 600);
                                // A popup may be empty when no room is left above or below the panel.
                                if (popup.w > 0 && popup.h > 0) {
                                    assert(inside(popup, width, height));
                                    assert(popup.y >= bar.body.y + bar.body.h || popup.y + popup.h <= bar.body.y);
                                }
                            }
                            ++layouts;
                        }
    // Invalid input yields no panel rather than an out-of-window one.
    assert(BeamCompactLayout::toolbar(1.0f, 63, 720, 4, 0, 0).buttons.empty());
    assert(BeamCompactLayout::toolbar(1.0f, 1280, 720, 0, 0, 0).buttons.empty());
    assert(BeamCompactLayout::toolbar(1.0f, 1280, 720, 17, 0, 0).buttons.empty());
    assert(BeamCompactLayout::toolbar(0.0f, 1280, 720, 4, 0, 0).buttons.empty());
    const auto bar = BeamCompactLayout::toolbar(1.0f, 1280, 720, 4, 0, 0);
    assert(BeamCompactLayout::popup(bar, -1, 1280, 720, 282, 200).w == 0 && BeamCompactLayout::popup(bar, 4, 1280, 720, 282, 200).w == 0);
    std::printf("PASS: compact Beam panel, %d layouts: panel, buttons and popups inside the window\n", layouts);
}

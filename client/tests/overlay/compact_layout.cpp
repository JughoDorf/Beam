// Compact Beam panel geometry: the panel, its buttons and popups stay inside the video window,
// and the fixed placement is centred at the top or the bottom edge.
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
                            assert(within(bar.logo, bar.body));
                            assert(bar.logo.x + bar.logo.w < bar.buttons.front().x);
                            for (size_t i = 0; i < bar.buttons.size(); ++i) {
                                assert(within(bar.buttons[i], bar.body));
                                if (i) assert(bar.buttons[i].x >= bar.buttons[i - 1].x + bar.buttons[i - 1].w);
                            }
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
    // Fixed placement: centred horizontally, top or bottom by choice, the same margin from either edge.
    int anchoredLayouts = 0;
    for (int width : {200, 480, 1280, 1920, 3840})
        for (int height : {120, 360, 720, 1080, 2160})
            for (float scale : {1.0f, 1.5f, 2.0f, 3.0f})
                for (int count : {1, 8, 9, 16}) {
                    const auto top = BeamCompactLayout::anchored(scale, width, height, count, false);
                    const auto bottom = BeamCompactLayout::anchored(scale, width, height, count, true);
                    assert(!top.buttons.empty() && !bottom.buttons.empty());
                    assert(inside(top.body, width, height) && inside(bottom.body, width, height));
                    for (const auto* bar : {&top, &bottom}) {
                        const int left = bar->body.x, right = width - bar->body.x - bar->body.w;
                        assert(left - right >= -1 && left - right <= 1);
                    }
                    assert(top.body.x == bottom.body.x && top.body.w == bottom.body.w);
                    const int above = top.body.y, below = height - bottom.body.y - bottom.body.h;
                    assert(above == below && above >= 1);
                    assert(top.body.y <= bottom.body.y);
                    ++anchoredLayouts;
                }
    {
        const auto top = BeamCompactLayout::anchored(1.0f, 1920, 1080, 9, false);
        const auto bottom = BeamCompactLayout::anchored(1.0f, 1920, 1080, 9, true);
        assert(top.body.y == 16 && bottom.body.y + bottom.body.h == 1080 - 16);
        assert(top.logo.x == top.body.x + 6);
        assert(top.buttons.front().x == top.logo.x + top.logo.w + 12);
    }
    int configuredLayouts = 0;
    for (int width : {64, 200, 480, 1280, 1920, 3840})
        for (int height : {64, 120, 360, 720, 1080, 2160})
            for (float dpi : {1.0f, 1.5f, 2.0f, 3.0f})
                for (int position = 0; position < 6; ++position)
                    for (bool automatic : {false, true})
                        for (int size : {50, 100, 200})
                            for (int margin : {0, 30, 300}) {
                                const auto panel = BeamCompactLayout::configured(dpi, width, height, 9, position, automatic, size, margin);
                                assert(panel.buttons.size() == 9);
                                assert(panel.body.x >= 0 && panel.body.y >= 0);
                                assert(panel.body.x+panel.body.w <= width && panel.body.y+panel.body.h <= height);
                                assert(within(panel.logo, panel.body));
                                assert(panel.logo.x + panel.logo.w < panel.buttons.front().x);
                                for (const auto& button : panel.buttons) {
                                    assert(button.x >= panel.body.x && button.y >= panel.body.y);
                                    assert(button.x+button.w <= panel.body.x+panel.body.w);
                                    assert(button.y+button.h <= panel.body.y+panel.body.h);
                                }
                                if (position < 2) assert(std::abs(2*panel.body.x+panel.body.w-width) <= 1);
                                const bool bottom = position == 1 || position >= 4;
                                assert(bottom ? 2*panel.body.y+panel.body.h >= height : 2*panel.body.y+panel.body.h <= height);
                                ++configuredLayouts;
                            }
    const auto small = BeamCompactLayout::configured(1, 800, 600, 9, 0, true, 100, 30);
    const auto large = BeamCompactLayout::configured(1, 1920, 1080, 9, 0, true, 100, 30);
    assert(small.body.h < large.body.h);
    for (int width : {20, 100, 260, 520}) {
        const int inset = BeamCompactLayout::sliderInset(width);
        assert(BeamCompactLayout::sliderValue(10+inset, 10, width) == 0);
        assert(BeamCompactLayout::sliderValue(10+width-inset, 10, width) == 100);
        assert(BeamCompactLayout::sliderValue(10+width/2, 10, width) == 50);
        assert(BeamCompactLayout::sliderValue(-1000, 10, width) == 0);
        assert(BeamCompactLayout::sliderValue(10000, 10, width) == 100);
    }
    std::printf("PASS: %d configurable panel layouts and volume slider bounds\n", configuredLayouts);
    // Invalid input yields no panel rather than an out-of-window one.
    assert(BeamCompactLayout::toolbar(1.0f, 63, 720, 4, 0, 0).buttons.empty());
    assert(BeamCompactLayout::toolbar(1.0f, 1280, 720, 0, 0, 0).buttons.empty());
    assert(BeamCompactLayout::toolbar(1.0f, 1280, 720, 17, 0, 0).buttons.empty());
    assert(BeamCompactLayout::toolbar(0.0f, 1280, 720, 4, 0, 0).buttons.empty());
    const auto bar = BeamCompactLayout::toolbar(1.0f, 1280, 720, 4, 0, 0);
    assert(BeamCompactLayout::popup(bar, -1, 1280, 720, 282, 200).w == 0 && BeamCompactLayout::popup(bar, 4, 1280, 720, 282, 200).w == 0);
    assert(BeamCompactLayout::anchored(1.0f, 63, 720, 4, true).buttons.empty());
    std::printf("PASS: compact Beam panel, %d layouts: panel, buttons and popups inside the window; "
                "%d fixed placements centred at the top or bottom\n", layouts, anchoredLayouts);
}

#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

/** Pixel geometry for the optional in-session icon panel. No OS window or
 * session command is created here. All rectangles stay within the video window. */
namespace BeamCompactLayout {
struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return w > 0 && h > 0 && px >= x && py >= y && px < x+w && py < y+h; }
};
struct Toolbar {
    float scale = 1;
    Rect body, grip, pin;
    std::vector<Rect> buttons;
};

inline int px(float value) { return int(std::lround(value)); }

inline Toolbar toolbar(float requestedScale, int windowWidth, int windowHeight, int count, int x, int y)
{
    Toolbar out;
    if (count < 1 || count > 16 || windowWidth < 64 || windowHeight < 64 ||
        !std::isfinite(requestedScale) || requestedScale <= 0) return out;
    const int nominalWidth = 12 + 14 + 4 + count*40 + (count-1)*4 + 8 + 28;
    out.scale = std::min(requestedScale, std::min((windowWidth-8.0f)/nominalWidth, (windowHeight-8.0f)/52.0f));
    const float s = out.scale;
    const int edge = std::max(1, px(4*s)), pad = std::max(1, px(6*s)), gap = std::max(1, px(4*s));
    const int button = std::max(1, px(40*s)), grip = std::max(1, px(14*s)), pin = std::max(1, px(28*s));
    const int divider = std::max(1, px(8*s));
    int width = 2*pad + grip + gap + count*button + (count-1)*gap + divider + pin;
    const int height = 2*pad + button;
    // Integer rounding at high DPI must not add pixels past the available edge.
    if (width > windowWidth-2*edge || height > windowHeight-2*edge) {
        return toolbar(s*.97f, windowWidth, windowHeight, count, x, y);
    }
    out.body = {std::clamp(x, edge, windowWidth-width-edge), std::clamp(y, edge, windowHeight-height-edge), width, height};
    out.grip = {out.body.x+pad, out.body.y+pad, grip, button};
    int cursor = out.grip.x+grip+gap;
    for (int i = 0; i < count; ++i) {
        out.buttons.push_back({cursor, out.body.y+pad, button, button});
        cursor += button + gap;
    }
    out.pin = {out.body.x+width-pad-pin, out.body.y+pad, pin, button};
    return out;
}

/** The popup uses the larger vertical side of the panel and clamps horizontally
 * around its owner. The caller fits only complete rows into this viewport. */
inline Rect popup(const Toolbar& toolbar, int owner, int windowWidth, int windowHeight,
                  int desiredWidth, int desiredHeight)
{
    if (owner < 0 || owner >= int(toolbar.buttons.size())) return {};
    const int edge = std::max(1, px(4*toolbar.scale)), gap = std::max(1, px(8*toolbar.scale));
    const auto& button = toolbar.buttons[owner];
    const int above = std::max(0, toolbar.body.y-gap-edge);
    const int below = std::max(0, windowHeight-toolbar.body.y-toolbar.body.h-gap-edge);
    const bool useBelow = desiredHeight <= below || below >= above;
    const int height = std::min(desiredHeight, useBelow ? below : above);
    const int width = std::min(desiredWidth, windowWidth-2*edge);
    return {std::clamp(button.x+button.w/2-width/2, edge, windowWidth-width-edge),
            useBelow ? toolbar.body.y+toolbar.body.h+gap : toolbar.body.y-gap-height, width, height};
}
}

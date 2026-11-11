#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

/** Pixel geometry for the optional in-session icon panel. No OS window or
 * session command is created here. All rectangles stay within the video window.
 * The panel anchors to a selected edge/corner and adapts to the window. */
namespace BeamCompactLayout {
struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return w > 0 && h > 0 && px >= x && py >= y && px < x+w && py < y+h; }
};
struct Toolbar {
    float scale = 1;
    Rect body;
    Rect logo;
    std::vector<Rect> buttons;
};

inline int px(float value) { return int(std::lround(value)); }

inline Toolbar toolbar(float requestedScale, int windowWidth, int windowHeight, int count, int x, int y)
{
    Toolbar out;
    if (count < 1 || count > 16 || windowWidth < 64 || windowHeight < 64 ||
        !std::isfinite(requestedScale) || requestedScale <= 0) return out;
    const int nominalWidth = 12 + (count+1)*40 + (count-1)*4 + 12;
    out.scale = std::min(requestedScale, std::min((windowWidth-8.0f)/nominalWidth, (windowHeight-8.0f)/52.0f));
    const float s = out.scale;
    const int edge = std::max(1, px(4*s)), pad = std::max(1, px(6*s)), gap = std::max(1, px(4*s));
    const int brandGap = std::max(1, px(12*s));
    const int button = std::max(1, px(40*s));
    const int width = 2*pad + (count+1)*button + (count-1)*gap + brandGap;
    const int height = 2*pad + button;
    // Integer rounding at high DPI must not add pixels past the available edge.
    if (width > windowWidth-2*edge || height > windowHeight-2*edge) {
        return toolbar(s*.97f, windowWidth, windowHeight, count, x, y);
    }
    out.body = {std::clamp(x, edge, windowWidth-width-edge), std::clamp(y, edge, windowHeight-height-edge), width, height};
    out.logo = {out.body.x+pad, out.body.y+pad, button, button};
    int cursor = out.logo.x + out.logo.w + brandGap;
    for (int i = 0; i < count; ++i) {
        out.buttons.push_back({cursor, out.body.y+pad, button, button});
        cursor += button + gap;
    }
    return out;
}

/** The fixed placement: horizontally centred, a margin away from the top or bottom edge. */
inline Toolbar anchored(float requestedScale, int windowWidth, int windowHeight, int count, bool bottom)
{
    const Toolbar probe = toolbar(requestedScale, windowWidth, windowHeight, count, 0, 0);
    if (probe.buttons.empty()) return probe;
    // A low window shrinks the margin evenly so top stays above bottom.
    const int margin = std::min(std::max(12, px(16*probe.scale)), (windowHeight-probe.body.h)/2);
    return toolbar(requestedScale, windowWidth, windowHeight, count, (windowWidth-probe.body.w)/2,
                   bottom ? windowHeight-probe.body.h-margin : margin);
}

/** Keep legacy positions 0/1 (top/bottom centre). New positions are top-left,
 * top-right, bottom-left and bottom-right. Margin is a percentage of bar height.
 * Auto size uses logical window dimensions; manual size still fits the window. */
inline Toolbar configured(float dpi, int width, int height, int count, int position,
                          bool automatic, int sizePercent, int marginPercent)
{
    if (!std::isfinite(dpi) || dpi <= 0) return {};
    const float factor = automatic ? std::clamp(std::min(width, height) / dpi / 900.0f, .8f, 1.25f)
                                   : std::clamp(sizePercent, 50, 200) / 100.0f;
    const auto probe = toolbar(dpi * factor, width, height, count, 0, 0);
    if (probe.buttons.empty()) return probe;
    const int gap = px(probe.body.h * std::clamp(marginPercent, 0, 300) / 100.0f);
    const int gapX = std::min(gap, (width - probe.body.w) / 2);
    const int gapY = std::min(gap, (height - probe.body.h) / 2);
    position = std::clamp(position, 0, 5);
    const bool bottom = position == 1 || position >= 4;
    const bool left = position == 2 || position == 4;
    const bool right = position == 3 || position == 5;
    return toolbar(probe.scale, width, height, count,
                   left ? gapX : right ? width - probe.body.w - gapX : (width - probe.body.w) / 2,
                   bottom ? height - probe.body.h - gapY : gapY);
}

// Slider painting and pointer input share the same inset, in row coordinates.
inline int sliderInset(int width) { return std::max(1, width / 14); }
inline int sliderValue(int x, int left, int width)
{
    const int inset = sliderInset(width);
    return std::clamp(px(100.0f * (x - left - inset) / std::max(1, width - 2*inset)), 0, 100);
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

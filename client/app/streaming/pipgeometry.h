#pragma once

#include <algorithm>

/** Local PiP geometry. Coordinates are client pixels, never remote input. */
namespace BeamPipGeometry {
struct Box { int x, y, w, h; };

inline Box constrain(Box box, int width, int height)
{
    width = std::max(1, width); height = std::max(1, height);
    box.w = std::clamp(box.w, std::min(180, width), width);
    box.h = std::clamp(box.h, std::min(120, height), height);
    box.x = std::clamp(box.x, 0, width - box.w);
    box.y = std::clamp(box.y, 0, height - box.h);
    return box;
}

inline Box initial(int width, int height, int scale = 100)
{
    const int w = std::min(width * 2 / 5, 384 * scale / 100);
    return constrain({width - w - 16, 16, w, w * 9 / 16 + 36 * scale / 100}, width, height);
}

inline Box move(Box box, int dx, int dy, int width, int height)
{
    box.x += dx; box.y += dy;
    return constrain(box, width, height);
}

inline Box resize(Box box, int dx, int dy, int width, int height)
{
    box = constrain(box, width, height);
    const int availableW = width-box.x, availableH = height-box.y;
    box.w = std::clamp(box.w+dx, std::min(180, availableW), availableW);
    box.h = std::clamp(box.h+dy, std::min(120, availableH), availableH);
    return box;
}
}

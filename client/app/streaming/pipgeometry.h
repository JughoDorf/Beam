#pragma once

#include <algorithm>
#include <cstdlib>

/** Local PiP geometry. Coordinates are client pixels, never remote input. */
namespace BeamPipGeometry {
struct Box { int x, y, w, h; };
enum class Corner { TopLeft, TopRight, BottomLeft, BottomRight };

inline bool left(Corner corner) { return corner == Corner::TopLeft || corner == Corner::BottomLeft; }
inline bool top(Corner corner) { return corner == Corner::TopLeft || corner == Corner::TopRight; }

/** Fit a 16:9 video plus its compact caption, including very small owners. */
inline Box fit(Box box, int width, int height, int caption)
{
    width = std::max(1, width); height = std::max(1, height);
    caption = std::clamp(caption, 0, height-1);
    const int maximum = std::max(1, std::min(width, (height-caption)*16/9));
    const int minimum = std::max(1, 180*caption/28);
    box.w = std::clamp(box.w, std::min(minimum, maximum), maximum);
    box.h = std::min(height, std::max(1, box.w*9/16)+caption);
    box.x = std::clamp(box.x, 0, width-box.w);
    box.y = std::clamp(box.y, 0, height-box.h);
    return box;
}

inline Corner nearest(Box box, int width, int height)
{
    const bool isLeft = box.x*2+box.w < width, isTop = box.y*2+box.h < height;
    return isTop ? (isLeft ? Corner::TopLeft : Corner::TopRight)
                 : (isLeft ? Corner::BottomLeft : Corner::BottomRight);
}

inline Box dock(Box box, Corner corner, int width, int height, int caption, int margin)
{
    box = fit(box, width, height, caption);
    const int mx = std::clamp(margin, 0, (std::max(1, width)-box.w)/2);
    const int my = std::clamp(margin, 0, (std::max(1, height)-box.h)/2);
    box.x = left(corner) ? mx : width-box.w-mx;
    box.y = top(corner) ? my : height-box.h-my;
    return box;
}

/** Resize from a corner while holding the opposite one fixed. */
inline Box resizeCorner(Box start, Corner corner, int dx, int dy, int width, int height, int caption)
{
    start = fit(start, width, height, caption);
    const int availableW = left(corner) ? start.x+start.w : width-start.x;
    const int availableH = top(corner) ? start.y+start.h : height-start.y;
    const int safeCaption = std::clamp(caption, 0, std::max(0, availableH-1));
    const int maximum = std::max(1, std::min(availableW, (availableH-safeCaption)*16/9));
    const int horizontal = left(corner) ? -dx : dx;
    const int vertical = (top(corner) ? -dy : dy)*16/9;
    const int delta = std::abs(horizontal) >= std::abs(vertical) ? horizontal : vertical;
    Box resized = start;
    const int minimum = std::max(1, 180*safeCaption/28);
    resized.w = std::clamp(start.w+delta, std::min(minimum, maximum), maximum);
    resized.h = std::max(1, resized.w*9/16)+safeCaption;
    if (left(corner)) resized.x = start.x+start.w-resized.w;
    if (top(corner)) resized.y = start.y+start.h-resized.h;
    return resized;
}

/** Only two intersecting edge strips form a resize handle; edges alone move. */
inline int cornerAt(int x, int y, int width, int height, int grip)
{
    const bool isLeft = x >= 0 && x < grip, isRight = x < width && x >= width-grip;
    const bool isTop = y >= 0 && y < grip, isBottom = y < height && y >= height-grip;
    if ((!isLeft && !isRight) || (!isTop && !isBottom)) return -1;
    return static_cast<int>(isTop ? (isLeft ? Corner::TopLeft : Corner::TopRight)
                                 : (isLeft ? Corner::BottomLeft : Corner::BottomRight));
}

inline Box initial(int width, int height, int scale = 100)
{
    const int w = std::min(width * 2 / 5, 384 * scale / 100);
    return dock({0, 0, w, 1}, Corner::TopRight, width, height, 28*scale/100, 16*scale/100);
}

}

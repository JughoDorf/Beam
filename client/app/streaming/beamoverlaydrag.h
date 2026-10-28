#pragma once
#include "SDL_compat.h"
#include <cmath>

/** Launcher position and drag threshold, in SDL window coordinates. No input
 * or rendering calls: the same bounds apply to painting and hit testing.
 * The launcher is attached to a window corner: it keeps that corner and a margin
 * proportional to its size when the window changes; a drag ends at the nearest corner. */
class BeamOverlayDrag
{
public:
    enum Corner { TopLeft = 0, TopRight = 1, BottomLeft = 2, BottomRight = 3 };

    SDL_Point position = {12, 12};
    Corner corner = TopLeft;
    int marginPercent = 100;  ///< Gap to the window edges in percent of the launcher size (settings).
    bool pressed = false;
    bool moved = false;

    /** Launcher size: about 5.5% of the window's short side in logical points,
     * 36..72 points, scaled by sizePercent (50..200), never more than a third of the short side. */
    static int launcherSize(float scale, int width, int height, int sizePercent = 100)
    {
        const float dpi = scale > 0.25f ? scale : 1.0f;
        const int shortSide = SDL_max(1, SDL_min(width, height));
        float points = shortSide / dpi * 0.055f;
        points = points < 36.0f ? 36.0f : (points > 72.0f ? 72.0f : points);
        points *= SDL_clamp(sizePercent, 50, 200) / 100.0f;
        return SDL_max(1, SDL_min((int)std::lround(points * dpi), shortSide / 3));
    }
    /** Gap between the launcher and the window edges: percent (0..300) of its size, at least 8 pixels. */
    static int margin(int buttonSize, int percent = 100) { return SDL_max(8, buttonSize * SDL_clamp(percent, 0, 300) / 100); }

    void begin(int x, int y)
    {
        pressed = true; moved = false;
        m_Start = {x,y}; m_Origin = position;
    }
    void move(int x, int y, int threshold)
    {
        const int dx=x-m_Start.x, dy=y-m_Start.y;
        if (SDL_abs(dx)>=threshold || SDL_abs(dy)>=threshold) moved=true;
        if (moved) position={m_Origin.x+dx,m_Origin.y+dy};
    }
    void constrain(int width, int height, int buttonSize)
    {
        position.x=SDL_clamp(position.x,0,SDL_max(0,width-buttonSize));
        position.y=SDL_clamp(position.y,0,SDL_max(0,height-buttonSize));
    }
    /** Place the launcher at its corner (outside a drag). */
    void anchor(int width, int height, int buttonSize)
    {
        // A large margin never pushes the launcher past the middle: it stays in its corner's quarter.
        const int gap = margin(buttonSize, marginPercent);
        const int gapX = SDL_min(gap, SDL_max(0, width / 2 - buttonSize));
        const int gapY = SDL_min(gap, SDL_max(0, height / 2 - buttonSize));
        position.x = (corner & 1) ? width - buttonSize - gapX : gapX;
        position.y = (corner & 2) ? height - buttonSize - gapY : gapY;
        constrain(width, height, buttonSize);
    }
    /** Attach to the corner nearest to the launcher's centre, then place it there. */
    void snap(int width, int height, int buttonSize)
    {
        const int cx = position.x + buttonSize / 2, cy = position.y + buttonSize / 2;
        corner = static_cast<Corner>((cx * 2 >= width ? 1 : 0) | (cy * 2 >= height ? 2 : 0));
        anchor(width, height, buttonSize);
    }
    bool finish() { pressed=false; return !moved; }
    SDL_Point menuPosition(int width, int height, int menuWidth, int menuHeight, int buttonSize) const
    {
        // Prefer below the button; near the bottom open above it.
        int y=position.y+buttonSize+4;
        if (y+menuHeight>height) y=position.y-menuHeight-4;
        return {SDL_clamp(position.x,0,SDL_max(0,width-menuWidth)),
                SDL_clamp(y,0,SDL_max(0,height-menuHeight))};
    }
private:
    SDL_Point m_Start = {}, m_Origin = {};
};

#pragma once
#include "SDL_compat.h"

/** Launcher position and drag threshold, in SDL window coordinates. No input
 * or rendering calls: the same bounds apply to painting and hit testing. */
class BeamOverlayDrag
{
public:
    SDL_Point position = {12, 12};
    bool pressed = false;
    bool moved = false;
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

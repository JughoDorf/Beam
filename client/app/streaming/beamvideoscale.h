#pragma once
#include <SDL.h>
/** Shared video/input rectangle: stretch keeps the complete destination. */
inline void beamFitVideo(SDL_Rect* src, SDL_Rect* dst, bool stretch)
{
    if (stretch || src->w <= 0 || src->h <= 0 || dst->w <= 0 || dst->h <= 0) return;
    const int height = SDL_ceilf((float)dst->w * src->h / src->w);
    const int width = SDL_ceilf((float)dst->h * src->w / src->h);
    if (height > dst->h) { dst->x += (dst->w - width) / 2; dst->w = width; }
    else { dst->y += (dst->h - height) / 2; dst->h = height; }
}

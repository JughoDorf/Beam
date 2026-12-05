#pragma once

#include <stdint.h>
#include <SDL3/SDL.h>

enum { BEAM_OVERLAY_MAX_ITEMS = 64, BEAM_OVERLAY_MAX_INK = 192 };

typedef struct {
    SDL_FRect rect;
    const uint16_t *text;
    uint32_t style;
} beam_overlay_item;

typedef struct {
    float x0, y0, x1, y1;
    float width, alpha;
    uint32_t color;
} beam_overlay_ink;

typedef struct beam_overlay beam_overlay;

#ifdef __cplusplus
extern "C" {
#endif
void beam_overlay_clear(beam_overlay **overlay);
void beam_overlay_update(beam_overlay **overlay, const beam_overlay_item *items, size_t count,
    const beam_overlay_ink *ink, size_t ink_count);
bool beam_overlay_draw(beam_overlay *overlay, SDL_Renderer *renderer, int width, int height, float dpi, SDL_Surface *logo);
uint32_t beam_overlay_render_count(const beam_overlay *overlay);
bool beam_rounded_rect(SDL_Renderer *renderer, SDL_Texture *texture, SDL_FRect rect, float radius, SDL_FColor color);
#ifdef __cplusplus
}
#endif

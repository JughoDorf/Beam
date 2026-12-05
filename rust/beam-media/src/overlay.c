#include "overlay.h"

// BeamPiP uses the SDL video renderer to composite its existing preview texture.
bool beam_rounded_rect(SDL_Renderer *renderer, SDL_Texture *texture, SDL_FRect rect,
    float radius, SDL_FColor color)
{
    static const float directions[4][2] = {
        {0, -1}, {1, 0}, {0, 1}, {-1, 0}
    };
    static const float arc[5][2] = {
        {1, 0}, {0.923880f, 0.382683f}, {0.707107f, 0.707107f}, {0.382683f, 0.923880f}, {0, 1}
    };
    const float centers[4][2] = {
        {rect.x + rect.w - radius, rect.y + radius},
        {rect.x + rect.w - radius, rect.y + rect.h - radius},
        {rect.x + radius, rect.y + rect.h - radius},
        {rect.x + radius, rect.y + radius}
    };
    SDL_Vertex vertices[21];
    int indices[60];
    vertices[0] = (SDL_Vertex){{rect.x + rect.w / 2, rect.y + rect.h / 2}, color, {0.5f, 0.5f}};
    for (int i = 0; i < 20; ++i) {
        const int corner = i / 5;
        const float *start = directions[corner], *end = directions[(corner + 1) % 4];
        const float *step = arc[i % 5];
        const float x = centers[corner][0] + (start[0] * step[0] + end[0] * step[1]) * radius;
        const float y = centers[corner][1] + (start[1] * step[0] + end[1] * step[1]) * radius;
        vertices[i + 1] = (SDL_Vertex){
            {x, y}, color, {(x - rect.x) / rect.w, (y - rect.y) / rect.h}
        };
        indices[i * 3] = 0;
        indices[i * 3 + 1] = i + 1;
        indices[i * 3 + 2] = (i + 1) % 20 + 1;
    }
    return SDL_RenderGeometry(renderer, texture, vertices, 21, indices, 60);
}

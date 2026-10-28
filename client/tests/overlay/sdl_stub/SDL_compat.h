// Minimal SDL stand-in for header-only geometry tests (no SDL library needed).
#pragma once
#include <cstdlib>
typedef struct SDL_Point { int x, y; } SDL_Point;
#define SDL_max(a, b) ((a) > (b) ? (a) : (b))
#define SDL_min(a, b) ((a) < (b) ? (a) : (b))
#define SDL_clamp(x, a, b) ((x) < (a) ? (a) : ((x) > (b) ? (b) : (x)))
#define SDL_abs(x) std::abs(x)

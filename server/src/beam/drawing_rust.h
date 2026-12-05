#pragma once

#include "drawing.h"
#include "server_info_rust.h"

namespace beam::drawing {
  struct Geometry {
    std::int32_t x, y, width, height;
    bool operator==(const Geometry &) const = default;
  };

  struct Brush {
    std::uint32_t color;
    std::int32_t thickness, opacity;
  };

  struct Payload {
    std::int32_t app, seconds;
    Brush brush;
    bool eraser, clear;
    char stroke[64];
    std::size_t stroke_len;
    point_t points[32];
    std::size_t point_count;
  };

  struct Batch {
    server_info::Text owner, key, display;
    Geometry geometry;
    Brush brush;
    std::int32_t seconds;
    bool eraser, clear;
    const point_t *points;
    std::size_t count;
  };

  struct Layer {
    server_info::Text display;
    Geometry geometry;
    std::uint32_t color;
    std::int32_t thickness;
    std::uint8_t alpha;
    const point_t *points;
    std::size_t count;
  };

#ifdef BEAM_RUST_HOST
  struct Canvas;
  using Visit = void (*)(void *, const Layer *) noexcept;

  extern "C" std::uint16_t beam_drawing_decode(server_info::Text body, server_info::Text epoch, Payload *out);
  extern "C" Canvas *beam_drawing_create();
  extern "C" void beam_drawing_destroy(Canvas *);
  extern "C" bool beam_drawing_apply(Canvas *, const Batch *, std::uint64_t now_ms);
  // Layer data is borrowed until the next call that mutates this canvas.
  extern "C" std::uint32_t beam_drawing_frame(Canvas *, std::uint64_t now_ms, bool *redraw, Visit, void *);
#endif
}

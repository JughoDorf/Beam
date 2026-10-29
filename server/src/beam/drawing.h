#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace beam::drawing {
  // Protocol 1 has no client lifetime field. Its fixed compatibility default
  // is not an account setting; protocol 2 supplies all brush settings per stroke.
  constexpr int legacy_lifetime_seconds = 5;
  struct point_t { int x, y; }; // 0..10000 within the captured monitor.
  struct command_t {
    std::string owner, stroke, display;
    int x = 0, y = 0, width = 0, height = 0;
    uint32_t color = 0xffca28;
    int seconds = legacy_lifetime_seconds;
    int thickness = 4;
    int opacity = 100; // Percent, independent from the final lifetime fade.
    bool eraser = false;
    bool clear = false;
    std::vector<point_t> points;
  };

  constexpr bool valid(const command_t &c) {
    if (c.owner.empty() || c.owner.size() > 256) return false;
    if (c.clear) return c.points.empty();
    if (c.stroke.empty() || c.stroke.size() > 64 || c.display.empty() || c.display.size() > 256 ||
        c.width <= 0 || c.height <= 0 || c.width > 16384 || c.height > 16384 ||
        int64_t(c.width) * c.height > 16000000 || c.seconds < 1 || c.seconds > 60 ||
        c.color > 0xffffff || c.thickness < 1 || c.thickness > 12 || c.opacity < 20 || c.opacity > 100 ||
        c.points.empty() || c.points.size() > 32) return false;
    for (const auto &p : c.points) if (p.x < 0 || p.x > 10000 || p.y < 0 || p.y > 10000) return false;
    return true;
  }

  /** Multiply the configured brush opacity by the last 500 ms lifetime fade. */
  constexpr uint8_t alpha(int opacity, int milliseconds_left) {
    return uint8_t(std::clamp(opacity, 20, 100) * 255 * std::clamp(milliseconds_left, 0, 500) / 50000);
  }

  /** Pixel-space intersection for an eraser gesture and one owned stroke.
   * Erasing removes an intersecting whole stroke; no cross-user or cross-screen edits.
   * Stroke storage is bounded separately to 512 points; commands carry at most 32. */
  inline bool erase_hits(const command_t &eraser, const command_t &stroke) {
    if (!eraser.eraser || eraser.owner != stroke.owner || eraser.display != stroke.display ||
        eraser.width != stroke.width || eraser.height != stroke.height || eraser.points.empty() || stroke.points.empty()) return false;
    struct pixel_t { double x, y; };
    const auto pixel = [&](point_t p) { return pixel_t {double(p.x) * (stroke.width - 1) / 10000,
                                                     double(p.y) * (stroke.height - 1) / 10000}; };
    const auto distance = [](pixel_t p, pixel_t a, pixel_t b) {
      const double dx = b.x - a.x, dy = b.y - a.y, squared = dx*dx + dy*dy;
      const double along = squared > 0 ? std::clamp(((p.x-a.x)*dx + (p.y-a.y)*dy) / squared, 0.0, 1.0) : 0;
      const double ex = p.x - (a.x + along*dx), ey = p.y - (a.y + along*dy);
      return ex*ex + ey*ey;
    };
    const auto cross = [](pixel_t a, pixel_t b, pixel_t p) { return (b.x-a.x)*(p.y-a.y) - (b.y-a.y)*(p.x-a.x); };
    const double radius = double(eraser.thickness + stroke.thickness) / 2;
    const double radius_squared = radius * radius;
    for (size_t e = 0; e < std::max<size_t>(1, eraser.points.size()-1); ++e) {
      const auto a = pixel(eraser.points[e]), b = pixel(eraser.points[std::min(e+1, eraser.points.size()-1)]);
      for (size_t s = 0; s < std::max<size_t>(1, stroke.points.size()-1); ++s) {
        const auto c = pixel(stroke.points[s]), d = pixel(stroke.points[std::min(s+1, stroke.points.size()-1)]);
        if (std::max(a.x,b.x)+radius < std::min(c.x,d.x) || std::max(c.x,d.x)+radius < std::min(a.x,b.x) ||
            std::max(a.y,b.y)+radius < std::min(c.y,d.y) || std::max(c.y,d.y)+radius < std::min(a.y,b.y)) continue;
        const double c1 = cross(a,b,c), c2 = cross(a,b,d), c3 = cross(c,d,a), c4 = cross(c,d,b);
        if (((c1 <= 0 && c2 >= 0) || (c1 >= 0 && c2 <= 0)) &&
            ((c3 <= 0 && c4 >= 0) || (c3 >= 0 && c4 <= 0))) return true;
        if (std::min({distance(a,c,d),distance(b,c,d),distance(c,a,b),distance(d,a,b)}) <= radius_squared) return true;
      }
    }
    return false;
  }

  /** Bounded, asynchronous overlay commands. No input injection or media-thread work. */
  bool submit(command_t command);
}

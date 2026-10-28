#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace beam::drawing {
  struct point_t { int x, y; }; // 0..10000 within the captured monitor.
  struct command_t {
    std::string owner, stroke, display;
    int x = 0, y = 0, width = 0, height = 0;
    uint32_t color = 0xffca28;
    int seconds = 5;
    int thickness = 4;
    bool clear = false;
    std::vector<point_t> points;
  };

  constexpr bool valid(const command_t &c) {
    if (c.owner.empty() || c.owner.size() > 256) return false;
    if (c.clear) return c.points.empty();
    if (c.stroke.empty() || c.stroke.size() > 64 || c.display.empty() || c.display.size() > 256 ||
        c.width <= 0 || c.height <= 0 || c.width > 16384 || c.height > 16384 ||
        int64_t(c.width) * c.height > 16000000 || c.seconds < 1 || c.seconds > 60 ||
        c.color > 0xffffff || c.thickness < 1 || c.thickness > 12 || c.points.empty() || c.points.size() > 32) return false;
    for (const auto &p : c.points) if (p.x < 0 || p.x > 10000 || p.y < 0 || p.y > 10000) return false;
    return true;
  }

  /** Bounded, asynchronous overlay commands. No input injection or media-thread work. */
  bool submit(command_t command);
}

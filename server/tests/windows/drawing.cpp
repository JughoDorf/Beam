#include "src/beam/drawing.h"
#include <cassert>
#include <iostream>

int main() {
  using namespace beam::drawing;
  command_t c; c.owner = "paired-device|session|epoch"; c.stroke = "one"; c.display = "monitor";
  c.width = 1920; c.height = 1080; c.points = {{0, 0}, {10000, 10000}};
  assert(!valid(c)); // A stroke must supply a lifetime.
  c.seconds = 1; assert(valid(c));
  c.seconds = 60; assert(valid(c));
  auto bad = c; bad.owner.clear(); assert(!valid(bad));
  bad = c; bad.width = -1; assert(!valid(bad));
  bad = c; bad.width = bad.height = 16000; assert(!valid(bad));
  bad = c; bad.points[0].x = -1; assert(!valid(bad));
  bad = c; bad.points[0].y = 10001; assert(!valid(bad));
  bad = c; bad.points.resize(33); assert(!valid(bad));
  bad = c; bad.seconds = 0; assert(!valid(bad));
  bad = c; bad.seconds = 61; assert(!valid(bad));
  bad = c; bad.color = 0x1000000; assert(!valid(bad));
  bad = c; bad.thickness = 0; assert(!valid(bad));
  bad = c; bad.thickness = 13; assert(!valid(bad));
  bad = c; bad.stroke.resize(65); assert(!valid(bad));
  bad = c; bad.opacity = 19; assert(!valid(bad));
  bad = c; bad.opacity = 101; assert(!valid(bad));
  c.clear = true; assert(!valid(c)); c.points.clear(); assert(valid(c));
  // Protocol 2: tool, opacity and lifetime per stroke.
  c = {}; c.owner = "paired-device|session|epoch"; c.stroke = "two"; c.display = "monitor";
  c.width = 1920; c.height = 1080; c.points = {{5000, 5000}};
  c.opacity = 60; c.seconds = 10; c.eraser = false; assert(valid(c));
  c.eraser = true; c.opacity = 100; assert(valid(c));
  std::cout << "PASS: drawing lifetime is required and bounded\n";
  return 0;
}

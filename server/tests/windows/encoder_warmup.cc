#include "src/beam/encoder_warmup.h"
#include <cassert>
#include <iostream>

using namespace std::chrono_literals;
namespace warmup = beam::encoder_warmup;

int main() {
  // Started by the service during boot: wait until boot-time driver initialization is over.
  assert(warmup::delay(30s, 0ms) == 90s);
  // Restarted later (settings saved, update): only keep the server's own startup free.
  assert(warmup::delay(3h, 0ms) == 15s);
  assert(warmup::delay(3h, 20s) == 0ms);
  assert(warmup::delay(119s, 14s) == 1s);
  // Never while a client is launching or streaming: the launch path probes as before.
  assert(warmup::allowed(false, 0));
  assert(!warmup::allowed(true, 0));
  assert(!warmup::allowed(false, 1));
  std::cout << "PASS: early encoder probe waits for boot, never runs during a launch or stream\n";
}

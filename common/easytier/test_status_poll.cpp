#include "status_poll.h"
#include <cassert>
#include <iostream>
using namespace beam::easytier;
using namespace std::chrono;
int main() {
  const auto start = StatusPoll::Clock::now();
  StatusPoll poll;
  assert(poll.due(false, start));
  poll.completed(false, start);
  assert(!poll.due(false, start + seconds(2)) && poll.due(false, start + seconds(3)));
  poll.completed(true, start + seconds(3));
  assert(!poll.due(false, start + seconds(32)) && poll.due(false, start + seconds(33)));
  assert(!poll.due(true, start + seconds(5)) && poll.due(true, start + seconds(6)));
  poll.completed(false, start + seconds(6));
  assert(!poll.due(false, start + seconds(35))); // A transient status failure cannot restart fast polling.
  assert(poll.due(true, start + hours(8))); // Reopening after suspend asks for fresh status immediately.
  for (bool observed : {false, true}) {
    StatusPoll running; running.completed(true, start);
    int queries = 0;
    for (int ms = 100; ms <= 300000; ms += 100) {
      const auto now = start + milliseconds(ms);
      if (running.due(observed, now)) { ++queries; running.completed(true, now); }
    }
    assert(queries == (observed ? 100 : 10));
  }
  std::cout << "PASS: bounded startup/status cadence, suspend, transient failures; 90% fewer CLI starts when hidden\n";
}

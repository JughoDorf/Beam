#pragma once
#include <chrono>

namespace beam::easytier {
/** Status collection is independent of packet forwarding. After adapter setup, avoid
 * starting the CLI every three seconds when no interface is displaying its results. */
class StatusPoll {
public:
  using Clock = std::chrono::steady_clock;
  bool due(bool observed, Clock::time_point now = Clock::now()) const {
    return !polled_ || now - last_ >= std::chrono::seconds(!initialized_ || observed ? 3 : 30);
  }
  void completed(bool ready, Clock::time_point now = Clock::now()) {
    initialized_ = initialized_ || ready;
    polled_ = true;
    last_ = now;
  }
private:
  Clock::time_point last_ {};
  bool polled_ = false, initialized_ = false;
};
}

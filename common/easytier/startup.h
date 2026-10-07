#pragma once
#include <chrono>

namespace beam::easytier {
// Bound initial adapter setup without turning a later missed status query
// (load, suspend/resume or temporary RPC loss) into a fatal startup failure.
class StartupDeadline {
public:
  using Clock = std::chrono::steady_clock;
  explicit StartupDeadline(bool server, Clock::time_point started = Clock::now()):
    deadline_(started + std::chrono::seconds(server ? 20 : 90)) {}
  bool expired(bool ready, Clock::time_point now = Clock::now()) {
    initialized_ = initialized_ || ready;
    return !initialized_ && now > deadline_;
  }
private:
  Clock::time_point deadline_;
  bool initialized_ = false;
};
}

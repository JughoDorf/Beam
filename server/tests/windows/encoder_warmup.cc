#include "src/beam/encoder_warmup.h"
#include <cassert>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace warmup = beam::encoder_warmup;

// The probe starts first and waits inside the real gate until a launch/resume
// thread has reached its entry point. No sleeps or hardware probes are involved.
void check_launch_waits_for_probe() {
  warmup::gate_t gate;
  std::mutex state_mutex;
  std::condition_variable changed;
  bool probe_entered = false;
  bool launch_entered = false;
  bool probe_finished = false;
  std::vector<int> order;
  std::thread early_probe([&] {
    const bool ran = gate.probe_if_idle([] { return 0; }, [&] {
      std::unique_lock lock {state_mutex};
      probe_entered = true;
      order.push_back(1);
      changed.notify_all();
      changed.wait(lock, [&] { return launch_entered; });
      // begin_launch cannot return while this probe callback holds the gate.
      order.push_back(2);
      probe_finished = true;
    });
    assert(ran);
  });
  std::thread launch_or_resume([&] {
    {
      std::unique_lock lock {state_mutex};
      changed.wait(lock, [&] { return probe_entered; });
      launch_entered = true;
      changed.notify_all();
    }
    gate.begin_launch();
    std::lock_guard lock {state_mutex};
    assert(probe_finished);
    order.push_back(3);
  });
  early_probe.join();
  launch_or_resume.join();
  assert((order == std::vector<int> {1, 2, 3}));
  // An ended probe must not allow another one once launch/resume claimed the gate.
  assert(!gate.probe_if_idle([] { return 0; }, [] { assert(false); }));
}

// The early-probe thread is deliberately held before gate entry. A first launch
// claims the gate while there are still zero active sessions; the late probe is
// rejected after that thread is released, reproducing the original race ordering.
void check_late_probe_is_skipped() {
  warmup::gate_t gate;
  std::mutex state_mutex;
  std::condition_variable changed;
  bool ready = false;
  bool release_probe = false;
  bool ran = true;
  int probes = 0;
  std::thread early_probe([&] {
    {
      std::unique_lock lock {state_mutex};
      ready = true;
      changed.notify_all();
      changed.wait(lock, [&] { return release_probe; });
    }
    ran = gate.probe_if_idle([] { return 0; }, [&] { ++probes; });
  });
  {
    std::unique_lock lock {state_mutex};
    changed.wait(lock, [&] { return ready; });
  }
  gate.begin_launch();
  {
    std::lock_guard lock {state_mutex};
    release_probe = true;
  }
  changed.notify_all();
  early_probe.join();
  assert(!ran && probes == 0);
  // The launch claim is permanent, including after disconnect and repeated resumes.
  for (int i = 0; i < 100; ++i) {
    gate.begin_launch();
    assert(!gate.probe_if_idle([] { return 0; }, [&] { ++probes; }));
  }
  assert(probes == 0);
}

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
  warmup::gate_t active_session;
  assert(!active_session.probe_if_idle([] { return 1; }, [] { assert(false); }));
  // Repeat both controlled orderings for the shared launch and resume entry path.
  for (int i = 0; i < 100; ++i) {
    check_launch_waits_for_probe();
    check_late_probe_is_skipped();
  }
  std::cout << "PASS: boot delay, active-session rejection, 100 gated launch/resume orderings, "
               "100 delayed warmups and permanent launch claims\n";
}

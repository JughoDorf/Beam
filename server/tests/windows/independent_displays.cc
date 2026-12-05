/** Session isolation and capture ownership without changing the real desktop. */
#include "src/beam/capture_target.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace beam::screens;

int main() {
  assert(valid_channel("aE09_-"));
  for (const auto &bad : {std::string {}, std::string(65, 'a'), std::string {"a&appid=3"}, std::string {"../b"}}) {
    assert(!valid_channel(bad));
  }

  capture_target_t first {"A"}, second {"B"};
  int first_interrupted = 0, second_interrupted = 0;
  const auto initial = first.selection();
  assert(first.bind(initial, [&]() { ++first_interrupted; }));
  assert(second.bind(second.selection(), [&]() { ++second_interrupted; }));
  assert(first.opened(initial)); assert(second.opened(second.selection()));
  first.request("A");
  assert(first_interrupted == 0);
  first.request("B"); first.request("A");
  assert(first_interrupted == 2 && second_interrupted == 0);
  assert(second.requested() == "B" && second.active() == "B");
  // A -> B -> A still needs a fresh subscription: its old image event was stopped.
  assert(first.selection().name == initial.name && first.selection().revision != initial.revision);
  assert(!first.bind(initial, []() {}));
  assert(!first.opened(initial));
  first.unbind();
  assert(first.active().empty());
  assert(first.bind(first.selection(), [&]() { ++first_interrupted; }));
  assert(first.opened(first.selection()));
  first.request("C");
  assert(first_interrupted == 3 && first.active() == "A" && first.requested() == "C");
  first.unbind(); first.request("D");
  assert(first_interrupted == 3);

  capture_registry_t<int> registry;
  std::atomic<int> created {0};
  std::weak_ptr<int> last_created;
  auto factory = [&]() { auto value = std::make_shared<int>(++created); last_created = value; return value; };
  auto a = registry.acquire("A", factory);
  const auto wa = last_created;
  auto a2 = registry.acquire("A", factory);
  auto b = registry.acquire("B", factory);
  assert(a == a2 && a != b && created == 2);
  a.reset(); assert(!wa.expired());
  a2.reset(); assert(wa.expired());
  a = registry.acquire("A", factory);
  assert(created == 3 && *a == 3 && *b == 2);

  std::vector<std::shared_ptr<int>> subscribers(32);
  std::vector<std::thread> threads;
  for (std::size_t i = 0; i < subscribers.size(); ++i) {
    threads.emplace_back([&, i]() { subscribers[i] = registry.acquire("C", factory); });
  }
  for (auto &thread : threads) thread.join();
  assert(created == 4);
  for (const auto &subscriber : subscribers) assert(subscriber == subscribers.front());
  const auto wc = last_created;
  subscribers.clear(); assert(wc.expired());

  // Teardown may join a GPU thread. A new capture of that monitor must wait,
  // but another monitor must remain available while that join is blocked.
  struct slow_capture_t {
    std::function<void()> teardown;
    ~slow_capture_t() { if (teardown) teardown(); }
  };
  capture_registry_t<slow_capture_t> slow_registry;
  std::mutex gate;
  std::condition_variable changed;
  bool closing = false, release = false, finished = false;
  auto slow = slow_registry.acquire("A", [&]() {
    auto value = std::make_shared<slow_capture_t>();
    value->teardown = [&]() {
      std::unique_lock lock {gate};
      closing = true; changed.notify_all();
      assert(changed.wait_for(lock, std::chrono::seconds(5), [&]() { return release; }));
      finished = true;
    };
    return value;
  });
  std::thread closer([&]() { slow.reset(); });
  {
    std::unique_lock lock {gate};
    assert(changed.wait_for(lock, std::chrono::seconds(5), [&]() { return closing; }));
  }
  std::atomic<bool> recreated {false};
  std::thread opener([&]() {
    auto reopened = slow_registry.acquire("A", [&]() {
      std::lock_guard lock {gate};
      assert(finished);
      recreated = true;
      return std::make_shared<slow_capture_t>();
    });
  });
  auto unrelated = slow_registry.acquire("B", []() { return std::make_shared<slow_capture_t>(); });
  assert(unrelated && !recreated);
  { std::lock_guard lock {gate}; release = true; changed.notify_all(); }
  closer.join(); opener.join();
  assert(recreated);

  assert(!registry.acquire("failed", []() { return std::shared_ptr<int> {}; }));
  try {
    registry.acquire("failed", []() -> std::shared_ptr<int> { throw std::runtime_error("capture failed"); });
    assert(false);
  } catch (const std::runtime_error &) {
  }
  assert(registry.acquire("failed", []() { return std::make_shared<int>(7); }));

#ifdef BEAM_RUST_HOST
  // Rust reserves the opening slot for A while the factory runs. Another
  // monitor can acquire a source immediately, and A cannot open twice.
  capture_registry_t<int> opening_registry;
  bool opening = false;
  bool allow_open = false;
  std::shared_ptr<int> primary, secondary;
  std::thread opening_thread([&]() {
    primary = opening_registry.acquire("A", [&]() {
      std::unique_lock lock {gate};
      opening = true;
      changed.notify_all();
      assert(changed.wait_for(lock, std::chrono::seconds(5), [&]() { return allow_open; }));
      return std::make_shared<int>(9);
    });
  });
  {
    std::unique_lock lock {gate};
    assert(changed.wait_for(lock, std::chrono::seconds(5), [&]() { return opening; }));
  }
  std::thread waiter([&]() {
    secondary = opening_registry.acquire("A", []() {
      assert(false && "another factory is already opening A");
      return std::shared_ptr<int> {};
    });
  });
  auto parallel = opening_registry.acquire("B", []() { return std::make_shared<int>(10); });
  assert(parallel && *parallel == 10);
  { std::lock_guard lock {gate}; allow_open = true; changed.notify_all(); }
  opening_thread.join();
  waiter.join();
  assert(primary && primary == secondary && primary != parallel);
#endif

  capture_target_t raced {"A"};
  threads.clear();
  for (int i = 0; i < 8; ++i) {
    threads.emplace_back([&, i]() {
      for (int n = 0; n < 1000; ++n) {
        raced.request(std::to_string(i));
        const auto choice = raced.selection();
        raced.bind(choice, []() {});
        raced.opened(choice);
        (void) raced.active();
        raced.unbind();
      }
    });
  }
  for (auto &thread : threads) thread.join();
  raced.request("final");
  assert(raced.selection().name == "final");
  std::cout << "PASS: isolated targets, rapid return, stale bind, shared capture, idle release, concurrent acquisition\n";
}

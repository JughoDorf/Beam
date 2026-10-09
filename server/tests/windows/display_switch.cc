// Screen switch state used by video.cpp: requests made while another screen opens must not be lost.
#include "src/beam/display_switch.h"

#include <cassert>
#include <iostream>
#include <optional>

namespace {
  using namespace std::chrono_literals;

  /** @brief The capture thread of video.cpp around one single-slot switch event (safe::event_t). */
  struct capture_t {
    beam::screens::switch_state_t state;
    std::vector<std::string> screens {"A", "B", "C"};
    std::optional<int> event;
    int reinits = 0;

    explicit capture_t(const std::string &first) {
      state.finish(first);
    }

    void request(const std::string &name) {
      if (state.request(name)) event = -1;
    }

    void hotkey(int index) {
      event = index;
    }

    /** @brief beam_switch_index(): resolve the pending event and start opening its screen. */
    void resolve() {
      assert(event);
      const int value = *event;
      event.reset();
      ++reinits;
      auto index = std::find(screens.begin(), screens.end(), state.active) - screens.begin();
      if (value >= 0) {
        index = value;
      } else if (const auto found = std::find(screens.begin(), screens.end(), state.requested); found != screens.end()) {
        index = found - screens.begin();
      }
      state.begin(screens[index], value >= 0);
    }

    /** @brief reset_display() succeeded: beam_switch_finished() and a follow-up event if needed. */
    void open() {
      state.finish(state.opening);
      if (state.followup(screens)) event = -1;
    }

    /** @brief Let the capture thread handle every pending switch. */
    void settle() {
      while (event) {
        resolve();
        open();
      }
    }
  };
}  // namespace

int main() {
  {
    capture_t capture("A");
    capture.request("A");
    assert(!capture.event);  // The screen already captured needs no reinitialization.
    capture.request("B");
    capture.settle();
    assert(capture.state.active == "B" && capture.reinits == 1);
  }
  {
    // A -> B -> A: the return arrives while B opens. The old comparison with the active
    // screen (still A) raised nothing and the capture stayed on B.
    capture_t capture("A");
    capture.request("B");
    capture.resolve();
    capture.request("A");
    assert(capture.event);
    capture.open();
    assert(capture.state.active == "B");
    capture.settle();
    assert(capture.state.active == "A" && capture.reinits == 2);
  }
  {
    // The return arrives before the capture resolved B: the pending event resolves to A.
    capture_t capture("A");
    capture.request("B");
    capture.request("A");
    capture.settle();
    assert(capture.state.active == "A" && capture.reinits == 1);
  }
  {
    // A -> B -> C quickly: the last choice wins after one more switch.
    capture_t capture("A");
    capture.request("B");
    capture.resolve();
    capture.request("C");
    capture.open();
    capture.settle();
    assert(capture.state.active == "C" && capture.reinits == 2);
  }
  {
    // Repeating the screen being opened does not restart the capture again.
    capture_t capture("A");
    capture.request("B");
    capture.resolve();
    capture.request("B");
    assert(!capture.event);
    capture.open();
    capture.settle();
    assert(capture.state.active == "B" && capture.reinits == 1);
  }
  {
    // An unavailable screen keeps the current one and does not loop.
    capture_t capture("A");
    capture.request("X");
    capture.settle();
    assert(capture.state.active == "A" && capture.reinits == 1 && !capture.event);
  }
  {
    // Moonlight Ctrl+Alt+Shift+F-keys replace the client's choice instead of being undone.
    capture_t capture("B");
    capture.request("B");
    capture.hotkey(0);
    capture.settle();
    assert(capture.state.active == "A" && capture.state.requested == "A" && capture.reinits == 1);
  }
  {
    // While no capture runs, the request only selects the screen of the next stream.
    beam::screens::switch_state_t state;
    assert(!state.request("B"));
    assert(state.requested == "B" && !state.take_request_time());
    state.finish("B");
    assert(!state.request("B"));
    assert(!state.request(""));  // Virtual screen streams never switch the shared capture.
  }
  {
    beam::screens::switch_state_t state;
    state.finish("A");
    const auto now = std::chrono::steady_clock::now();
    assert(state.request("B", now));
    assert(state.take_request_time() == now && !state.take_request_time());

    beam::screens::switch_timing_t timing {now, now + 12ms, now + 95ms, now + 160ms, now + 410ms};
    const auto line = timing.summary("\\\\.\\DISPLAY2", now + 433ms);
    assert(line == "Beam: display switch to [\\\\.\\DISPLAY2]: wait 12 ms, release 83 ms, enumerate 65 ms, "
                   "open 250 ms, first frame 23 ms, total 433 ms");
  }
  std::cout << "display switch state checks passed\n";
}

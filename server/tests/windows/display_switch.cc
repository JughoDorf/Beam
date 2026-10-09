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
      else event.reset();
    }

    void hotkey(int index) {
      state.request_hotkey();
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
      if (state.followup(screens, event.has_value())) event = -1;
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
    assert(capture.state.active == "A" && capture.reinits == 0);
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
    // A choice during initial opening is retained even before capture becomes active.
    capture_t capture("");
    capture.state.begin("A", false);
    capture.request("B");
    assert(!capture.event);
    capture.state.finish("A");
    assert(capture.state.followup({}, false));  // Initial direct open has no enumerated list yet.
    if (capture.state.followup(capture.screens, false)) capture.event = -1;
    capture.settle();
    assert(capture.state.active == "B" && capture.reinits == 1);
  }
  {
    // A late Moonlight hotkey must survive completion of the HTTP-requested B.
    capture_t capture("A");
    capture.request("B");
    capture.resolve();
    capture.request("A");
    capture.hotkey(2);
    capture.open();
    assert(capture.event == 2);
    capture.settle();
    assert(capture.state.active == "C" && capture.state.requested == "C" && capture.reinits == 2);
  }
  {
    // The reverse ordering also keeps the final HTTP choice.
    capture_t capture("A");
    capture.request("B");
    capture.resolve();
    capture.hotkey(2);
    capture.request("A");
    capture.open();
    capture.settle();
    assert(capture.state.active == "A" && capture.reinits == 2);
  }
  {
    // A newer HTTP choice before resolve must not be undone by the old hotkey value.
    capture_t capture("A");
    capture.hotkey(2);
    capture.request("B");
    capture.settle();
    assert(capture.state.active == "B" && capture.state.requested == "B");
  }
  {
    // Cancelling an unhandled hotkey with the current screen needs no restart.
    capture_t capture("A");
    capture.hotkey(2);
    capture.request("A");
    capture.settle();
    assert(capture.state.active == "A" && capture.reinits == 0);
  }
  {
    // Returning to the opening screen cancels an older pending return.
    capture_t capture("A");
    capture.request("B");
    capture.resolve();
    capture.request("A");
    capture.request("B");
    capture.open();
    capture.settle();
    assert(capture.state.active == "B" && capture.reinits == 1);
  }
  {
    // The timestamp of a request coalesced during release belongs to this switch only.
    beam::screens::switch_state_t state;
    const auto now = beam::screens::switch_state_t::clock::now();
    state.finish("A");
    assert(state.request("B", now));
    assert(state.take_request_time() == now);
    assert(state.request("C", now + 20ms));
    state.begin("C", false);
    state.finish("C");
    assert(!state.take_request_time());
    assert(state.request("B", now + 30ms));
    state.request_hotkey();
    assert(!state.take_request_time());
    state.begin("A", true);
    state.finish("A");
    assert(state.request("B", now + 35ms));
    state.begin("B", false);
    assert(state.request("A", now + 36ms));
    state.finish("B");
    assert(state.take_request_time() == now + 36ms);
    assert(state.request("C", now + 40ms));
    state.finish("");
    assert(!state.take_request_time());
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

/** Exhaustive permission checks; no input injection, settings or running server. */
#include "src/beam/access.h"
#include <cassert>
#include <cstdio>

int main() {
  using crypto::PERM;
  int cases = 0;
  for (bool enabled : {false, true}) for (bool desktop : {false, true}) for (bool controller : {false, true}) {
    const auto account = beam::access::account_permissions(enabled, desktop, controller);
    for (bool view : {false, true}) for (bool preview : {false, true}) {
      const auto rights = beam::access::effective_permissions(account, view, preview);
      assert(!!(rights & PERM::input_controller) == (enabled && controller && !preview));
      for (const auto input : {PERM::input_kbd, PERM::input_mouse, PERM::input_touch, PERM::input_pen,
                               PERM::clipboard_read, PERM::clipboard_set}) {
        assert(!!(rights & input) == (enabled && desktop && !view));
      }
      assert(!(rights & ~account));
      assert(!!(rights & PERM::_allow_view) == enabled);
      ++cases;
    }
  }
  std::printf("PASS: %d account/session combinations; controller-only cannot inject keyboard, mouse, touch, pen or clipboard; preview/disabled accounts cannot gain input\n", cases);
}

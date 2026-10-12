#include "src/beam/users.h"
#include "src/beam/connections.h"
#include "src/beam/display_policy.h"
#include <cassert>
#include <iostream>

int main() {
  // Assigned users override defaults; silent always wins, including PIN users.
  for (int mask = 0; mask < 16; ++mask) {
    beam::users::notifications_t settings {bool(mask & 1), bool(mask & 2), bool(mask & 4), bool(mask & 8)};
    for (bool disconnect : {false, true}) for (bool pin : {false, true}) for (bool silent : {false, true}) for (bool assigned : {false, true}) {
      assert(settings.allows(disconnect, pin, silent, assigned) ==
        (!silent && (assigned || (bool(mask & (pin ? 2 : 1)) && bool(mask & (disconnect ? 8 : 4))))));
      assert(settings.allows_client(pin, silent, assigned) == (!silent && (assigned || bool(mask & (pin ? 2 : 1)))));
      assert(!settings.allows(disconnect, pin, silent, assigned, true)); // Additional windows never announce another login/logout.
      assert(!settings.allows_pin_request(false, silent, assigned)); // Unknown account cannot bypass its future quiet mode.
      assert(settings.allows_pin_request(true, silent, assigned) == (!silent && (assigned || bool(mask & 2))));
    }
  }
  beam::connections::registry sessions;
  int first, second;
  assert(!sessions.remove(&first)); // Failed launch is never announced as a disconnect.
  sessions.add(&first, "Никита (Pixel)"); sessions.add(&second, "Гость (ТВ)");
  assert(sessions.snapshot().size() == 2);
  assert(sessions.remove(&first)); assert(!sessions.remove(&first)); // Only one disconnect per session.
  assert(sessions.snapshot().size() == 1); assert(sessions.remove(&second));

  using dd = config::video_t::dd_t;
  config::video_t configured {};
  configured.dd.configuration_option = dd::config_option_e::disabled;
  configured.dd.resolution_option = dd::resolution_option_e::manual;
  configured.dd.refresh_rate_option = dd::refresh_rate_option_e::manual;
  configured.virtual_display_primary = true;
  auto physical = beam::screens::session_config(configured, false);
  assert(physical.dd.configuration_option == dd::config_option_e::disabled);
  assert(physical.dd.resolution_option == dd::resolution_option_e::manual);
  auto virtual_screen = beam::screens::session_config(configured, true);
  assert(virtual_screen.dd.configuration_option == dd::config_option_e::ensure_primary);
  assert(virtual_screen.dd.resolution_option == dd::resolution_option_e::disabled);
  assert(virtual_screen.dd.refresh_rate_option == dd::refresh_rate_option_e::disabled);
  assert(configured.dd.configuration_option == dd::config_option_e::disabled); // No mutation of global physical policy.
  configured.virtual_display_primary = false;
  assert(beam::screens::session_config(configured, true).dd.configuration_option == dd::config_option_e::ensure_active);
  configured.virtual_display_only = true;
  assert(beam::screens::session_config(configured, true).dd.configuration_option == dd::config_option_e::ensure_only_display);
  std::cout << "PASS: 256 notification combinations, assigned-user priority, session lifecycle and virtual/physical display policies\n";
}

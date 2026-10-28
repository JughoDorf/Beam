#include "src/beam/network_adaptation.h"
#include <cstdio>
#include <stdexcept>

static void check(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
using beam::network::controller_t;

int main() {
  controller_t radio(28000, 120, true), legacy(28000, 120), moderate(28000, 120, true);
  for (uint64_t t = 0; t < 300000; t += 1000) {
    check(radio.update({1,119,1,1000,true},t) == 28000,
          "a long warning plus sub-2% radio loss cannot ratchet quality down");
    legacy.update({1,119,1,1000,true},t);
    moderate.update({1,116,4,1000,true},t);
    check(moderate.current() >= 28000 * 65 / 100,
          "moderate recurring loss without RTT growth has a quality safeguard");
  }
  check(legacy.current() == 2000, "regression fixture reproduces the old quality collapse");
  for (uint64_t t = 300000; t < 390000; t += 1000) moderate.update({1,119,1,1000,true},t);
  check(moderate.current() == 28000,
        "small recurring losses do not leave recovery probes unconfirmed forever");

  controller_t severe(28000, 120, true), rtt(28000,120,true), isolated(28000,120,true);
  for (uint64_t t = 0; t <= 5000; t += 1000) {
    severe.update({1,120,0,1000,false},t); rtt.update({1,120,0,1000,false},t);
    isolated.update({1,120,0,1000,false},t);
  }
  isolated.update({1,60,60,1000,false},6000);
  for (uint64_t t=7000;t<20000;t+=1000)isolated.update({1,116,4,1000,true},t);
  check(isolated.current() >= 28000 * 65 / 100,
        "an isolated severe burst cannot authorize later deep cuts for mild loss");
  for (uint64_t t=6000;t<30000;t+=1000) {
    severe.update({1,90,30,1000,true},t);
    rtt.update({80,116,4,1000,false},t);
  }
  check(severe.current()<28000*65/100, "sustained severe loss retains deep congestion backoff");
  check(rtt.current()<28000*65/100, "loss corroborated by RTT growth retains deep backoff");
  controller_t blackout(28000,120,true);
  check(blackout.update({1,0,120,0,true},0)==14000, "startup blackout retains immediate original response");
  blackout.update({1,0,120,0,true},1000); blackout.update({1,0,120,0,true},2000);
  check(blackout.current() == 3500, "blackout is not pinned above an unsuitable quality floor");

  beam::network::state_t state(28000,120,20,192,"quality-test",true,true);
  state.backend=1;
  for(uint64_t t=0;t<300000;t+=1000) state.feedback({1,119,1,1000,true},t);
  check(state.budget_kbps == 28000 && state.frame_limit_fps == 0,
        "the production per-stream state enables the guard without changing healthy FPS");
  std::puts("PASS: quality-collapse replay, recurring radio loss, bounded quality cuts, recovery and real congestion");
}

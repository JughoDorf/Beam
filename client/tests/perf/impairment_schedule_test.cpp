// Fake-clock regression of the actual service policy used by udp_impair's new profiles.
#include "impairment_schedule.h"
#include <cstdio>
#include <cstdlib>

using beam::measurement::capacity_schedule_t;
static void require(bool value, const char *reason) {
  if (!value) { std::fprintf(stderr, "FAIL schedule: %s\n", reason); std::exit(1); }
}
static bool near(double a, double b) { return std::abs(a - b) < 1e-8; }

int main() {
  capacity_schedule_t plain;
  require(plain.capacity(0) == 100e6 && plain.capacity(19.999) == 100e6, "healthy initial service");
  require(plain.capacity(20) == 40e6 && plain.capacity(49.999) == 40e6, "exact low-capacity interval");
  require(plain.capacity(50) == 100e6, "capacity restored on boundary");
  // 1000 bytes: 4000 bits before20s at100M, the rest afterwards at40M.
  require(near(plain.service_finish(19.999960, 1000), 20.000100), "packet crossing capacity drop uses both rates");
  // 4000 bits before50s at40M, the rest afterwards at100M.
  require(near(plain.service_finish(49.999900, 1000), 50.000040), "packet crossing restoration uses both rates");
  require(near(plain.service_finish(30, 1000), 30.0002), "plain step profile has no hidden outage");

  capacity_schedule_t full;
  unsigned admitted = 0;
  double last = 0;
  for (;;) {
    const auto next = full.offer(0, 1000);
    if (!next.accepted) break;
    require(next.finish > last && next.queued_seconds <= capacity_schedule_t::queue_limit, "FIFO serialized queue stays bounded");
    last = next.finish;
    require(++admitted < 1000, "constant-time capacity bound eventually tail-drops");
  }
  require(admitted >= 624 && admitted <= 625, "50ms queue at100Mbit stores at most625 packets of1000 bytes");
  const auto drained = full.offer(1, 1000);
  require(drained.accepted && near(drained.finish, 1.000080), "rejected traffic does not reserve future service");
  require(!full.offer(-1, 1000).accepted && !full.offer(1, 0).accepted &&
          !full.offer(1, 65537).accepted, "invalid workload cannot grow the queue");

  capacity_schedule_t stalled(true);
  require(stalled.capacity(30) == 0 && stalled.capacity(30.120) == 40e6, "optional outage has exact finite boundaries");
  require(near(stalled.service_finish(29.999900, 1000), 30.120100), "in-flight packet pauses service through outage");
  require(!stalled.offer(30, 1000).accepted, "long outage cannot hide120ms in50ms queue");
  const auto first = stalled.offer(30.080, 1000);
  const auto second = stalled.offer(30.080, 1000);
  require(first.accepted && second.accepted && near(first.finish, 30.1202) && near(second.finish, 30.1204),
          "outage backlog drains at40Mbit instead of one shared timestamp");
  require(first.queued_seconds <= .05 && second.queued_seconds <= .05, "outage queue limit includes blocked service");

  // Dense arrivals across every transition: FIFO, finite queue and serializer spacing.
  capacity_schedule_t sustained(true);
  double previous = -1;
  unsigned dropped = 0;
  for (unsigned i = 0; i < 600000; ++i) {
    const double at = i / 10000.; // offered80Mbit/s, including the40Mbit bottleneck
    const auto packet = sustained.offer(at, 1000);
    if (!packet.accepted) { ++dropped; continue; }
    require(packet.queued_seconds <= .05, "long simulation has no queue over50ms");
    if (previous >= 0) {
      require(packet.finish > previous, "no duplicate send deadline or reordering at recovery");
      require(packet.finish + 1e-8 >= sustained.service_finish(previous, 1000), "every admitted packet consumes actual link service");
    }
    previous = packet.finish;
  }
  require(dropped > 100000 && previous > 59.99, "sustained overload drops then resumes after recovery");
  std::puts("PASS fake-clock capacity schedule: transitions, FIFO,50ms queue, outage serialization and recovery");
}

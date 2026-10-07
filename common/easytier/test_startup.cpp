#include "startup.h"
#include <iostream>
#include <stdexcept>
using namespace beam::easytier;
using namespace std::chrono;
static void check(bool value, const char *label) {
  if (!value) throw std::runtime_error(label);
  std::cout << "PASS: " << label << '\n';
}
int main() {
  const StartupDeadline::Clock::time_point start {};
  StartupDeadline server(true, start), client(false, start);
  check(!server.expired(false, start + seconds(19)), "Server has time to create its first adapter");
  check(server.expired(false, start + seconds(21)), "Server that never becomes usable fails promptly");
  check(!client.expired(false, start + seconds(89)), "Client DHCP has its own longer initial deadline");
  check(client.expired(false, start + seconds(91)), "Client that never becomes usable still times out");
  for (bool role : {true, false}) {
    StartupDeadline node(role, start);
    check(!node.expired(true, start + seconds(5)), "Usable adapter completes startup");
    check(!node.expired(false, start + seconds(95)), "A missed RPC query cannot stop an established network");
    check(!node.expired(false, start + hours(8)), "Suspend/resume does not reapply the initial timeout");
    check(!node.expired(true, start + hours(8) + seconds(3)), "Status polling can recover on the same node");
  }
}

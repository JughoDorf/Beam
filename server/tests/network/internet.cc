#include "src/beam/internet.h"
#include "src/beam/shared_network.h"
#include <cassert>
#include <iostream>

int main() {
  using namespace beam::shared_network;
  assert(!contains(0x0AC87A01));
  set(0x0AC87A00); // 10.200.122.0/24, host order; no OS routes or adapter.
  assert(contains(0x0AC87A01) && contains(0x0AC87AFF));
  assert(!contains(0x0AC87B01) && !contains(0xC0A86432));
  set(0); assert(!contains(0x0AC87A01));
  using beam::internet::ipv4_scope;
  for (const auto &text : {"100.64.0.0", "100.127.255.255"}) assert(ipv4_scope(text) == "shared");
  for (const auto &text : {"100.63.255.255", "100.128.0.0", "172.15.255.255", "172.32.0.0", "8.8.8.8"})
    assert(ipv4_scope(text) == "public");
  for (const auto &text : {"10.0.0.1", "192.168.1.1", "172.16.0.0", "172.31.255.255"})
    assert(ipv4_scope(text) == "private");
  for (const auto &text : {"0.0.0.0", "127.0.0.1", "169.254.1.1", "224.1.1.1", "255.255.255.255",
       "192.0.2.1", "198.51.100.1", "203.0.113.1", "198.18.0.0", "198.19.255.255"})
    assert(ipv4_scope(text) == "reserved");
  for (const auto &text : {"256.1.1.1", "1.2.3", "1.2.3.4.5", "1..2.3", "1.2.3.4\n", "01.2.3.4", "::1", "router"})
    assert(ipv4_scope(text) == "invalid");
  assert(ipv4_scope("") == "unknown");
  for (int base : {1029, 47000, 49000, 65514}) {
    const auto ports = beam::internet::ports(base);
    assert(ports.size() == 6);
    for (const auto &port : ports) assert(port.port >= 1024 && port.port <= 65535 && port.port != base + 1);
    assert(ports[0].port == base - 5 && ports[0].protocol == std::string("TCP"));
    assert(ports[2].port == base + 21 && ports[3].port == base + 9 && ports[5].port == base + 11);
  }
  std::cout << "PASS: IPv4/CGNAT boundaries and streaming port families (admin excluded)\n";
}

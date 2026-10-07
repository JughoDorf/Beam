#include "nodes.h"
#include <cassert>
#include <iostream>
using namespace beam::easytier;
template<class F> void rejects(F action) {
  bool rejected = false; try { action(); } catch (const std::invalid_argument &) { rejected = true; }
  assert(rejected);
}
int main() {
  const auto defaults = catalog_nodes(fallback_nodes());
  assert(peers(defaults).size() == 5);
  assert(normalize_nodes("tcp://node.example:11010\n tcp://node.example:11010 udp://node.example:11010") ==
         "tcp://node.example:11010\nudp://node.example:11010");
  for (const auto &bad : {"", "tcp://localhost:11010", "udp://router.local:11010", "tcp://10.0.0.1:11010",
                          "https://node.example:11010", "tcp://node.example:0", "tcp://node.example:11010\nsecret=bad"})
    rejects([&] { catalog_nodes(bad); });
  rejects([] { catalog_nodes(std::string(2049, 'x')); });
  std::string tooMany; for (int i = 0; i < 9; ++i) tooMany += "tcp://node" + std::to_string(i) + ".example:11010 ";
  rejects([&] { catalog_nodes(tooMany); });
  const auto combined = peers(node_candidates("tcp://new.example:11010"));
  assert(combined.size() == 6 && combined.front() == "tcp://new.example:11010");
  assert(peers(node_candidates(defaults)).size() == 5);
  std::string full; for (int i = 0; i < 8; ++i) full += "tcp://node" + std::to_string(i) + ".example:11010 ";
  const auto reserved = peers(node_candidates(full));
  assert(reserved.size() == 8);
  for (const auto &uri : peers(defaults)) assert(std::find(reserved.begin(), reserved.end(), uri) != reserved.end());
  // Manual invitations continue to support a user's own LAN node.
  assert(normalize_nodes("udp://192.168.1.10:11010") == "udp://192.168.1.10:11010");
  const auto config = probe_toml("tcp://node.example:11010", std::string(32, 'a'), std::string(64, 'b'));
  for (const auto &flag : {"no_tun = true", "dhcp = false", "listeners = []", "disable_p2p = true",
                          "disable_udp_hole_punching = true", "disable_tcp_hole_punching = true", "disable_upnp = true"})
    assert(config.find(flag) != std::string::npos);
  assert(config.find("ipv4") == std::string::npos && config.find("routes") == std::string::npos);
  rejects([] { probe_toml("tcp://node.example:11010 udp://node.example:11010", std::string(32, 'a'), std::string(64, 'b')); });
  std::cout << "PASS: bounded catalogs, fallback, common pool, manual peers and isolated no-TUN probes\n";
}

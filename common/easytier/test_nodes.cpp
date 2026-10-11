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
  assert(peers(defaults).size() == 6);
  assert(normalize_nodes("tcp://node.example:11010\n tcp://node.example:11010 udp://node.example:11010") ==
         "tcp://node.example:11010\nudp://node.example:11010");
  for (const auto &bad : {"", "tcp://localhost:11010", "udp://router.local:11010", "tcp://10.0.0.1:11010",
                          "https://node.example:11010", "tcp://node.example:0", "tcp://node.example:11010\nsecret=bad",
                          "tcp://node..example:11010", "tcp://node.-example:11010", "tcp://node.example.:11010"})
    rejects([&] { catalog_nodes(bad); });
  rejects([] { catalog_nodes(std::string(catalog_bytes + 1, 'x')); });
  std::string large; for (int i = 0; i < 256; ++i) large += "tcp://node" + std::to_string(i) + ".example:11010 ";
  assert(parse_peers(catalog_nodes(large), catalog_limit, catalog_bytes).size() == 256);
  rejects([&] { catalog_nodes(large + "tcp://overflow.example:11010"); });
  rejects([&] { peers(large); }); // Download limits never relax the active profile bound.
  assert(catalog_nodes("tcp://NODE.example:11010 tcp://node.example:11010") == "tcp://node.example:11010");
  const auto combined = peers(node_candidates("tcp://new.example:11010"));
  assert(combined.size() == 7 && combined.front() == "tcp://new.example:11010");
  assert(peers(node_candidates(defaults)).size() == 6);
  std::string full; for (int i = 0; i < 8; ++i) full += "tcp://node" + std::to_string(i) + ".example:11010 ";
  const auto reserved = peers(node_candidates(full));
  assert(reserved.size() == 8);
  for (const auto &uri : peers(defaults)) assert(std::find(reserved.begin(), reserved.end(), uri) != reserved.end());
  const auto expanded = peers(node_candidates(defaults + '\n' + full));
  assert(expanded.size() == 8 && expanded.front() == "tcp://node0.example:11010");
  assert(node_candidates(defaults + '\n' + full) == node_candidates(full + '\n' + defaults));
  // Repeated protocols of one new host cannot crowd out independent backups.
  const auto diverse = peers(node_candidates("tcp://new.example:11010 udp://new.example:11010 tcp://new.example:11011 " + full));
  assert(diverse.size() == 8 && diverse[1] == "tcp://node0.example:11010");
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

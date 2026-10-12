#include "profile.h"
#include <cassert>
#include <iostream>
using namespace beam::easytier;
int main() {
  Profile p;
  p.network = "beam-" + std::string(32, 'a'); p.secret = std::string(64, 'b'); p.subnet = "10.213.91.0";
  p.peers = "tcp://node.example:11010\nudp://[2001:db8::1]:11010";
  assert(address(p) == "10.213.91.1:49000");
  assert(peers(parse(serialize(p)).peers).size() == 2);
  for (const auto &invalid : {"tcp://node:0", "tcp://node:65536", "tcp://node:11010\nsecret=oops", "tcp://node:11010\"", "--config-file=evil", "https://node:11010"}) {
    auto bad = p; bad.peers = invalid;
    bool rejected = false; try { serialize(bad); } catch (...) { rejected = true; }
    assert(rejected);
  }
  auto bad = p; bad.subnet = "0.0.0.0";
  bool rejected = false; try { toml(bad); } catch (...) { rejected = true; } assert(rejected);
  rejected = false; try { parse(serialize(p) + "secret=duplicate\n"); } catch (...) { rejected = true; } assert(rejected);
  const auto server = toml(p);
  assert(server.find("enable_encryption = true") != std::string::npos);
  assert(server.find("relay_network_whitelist = \"\"") != std::string::npos);
  assert(server.find("disable_upnp = true") != std::string::npos);
  // Active P2P establishment, direct shortest-hop route and relay fallback.
  for (const auto &role : {p, [&] { auto client = p; client.server = false; return client; }()}) {
    const auto automatic = toml(role);
    for (const auto &flag : {"disable_p2p = false", "lazy_p2p = false", "need_p2p = true", "latency_first = false", "p2p_only = false"})
      assert(automatic.find(flag) != std::string::npos);
    auto restricted = role; restricted.direct_only = true;
    assert(toml(restricted).find("p2p_only = true") != std::string::npos);
    assert(parse(serialize(restricted)).direct_only);
  }
  assert(server.find("enable_kcp_proxy = false") != std::string::npos && server.find("enable_quic_proxy = false") != std::string::npos);
  assert(server.find("proxy_network") == std::string::npos && server.find("exit_nodes") == std::string::npos);
  const auto exported = client_configuration(p);
  assert(p.server && p.listen == 11010);
  assert(exported.find("dhcp = true") != std::string::npos && exported.find("ipv4 = ") == std::string::npos);
  assert(exported.find("udp://0.0.0.0:0") != std::string::npos && exported.find("rpc") == std::string::npos);
  assert(exported.find("routes = [\"10.213.91.0/24\"]") != std::string::npos && exported.find("0.0.0.0/0") == std::string::npos);
  assert(exported.find(p.network) != std::string::npos && exported.find(p.secret) != std::string::npos);
  assert(exported.find("enable_encryption = true") != std::string::npos && exported.find("enable_exit_node = false") != std::string::npos);
  assert(exported.find("enable_kcp_proxy = false") != std::string::npos && exported.find("enable_quic_proxy = false") != std::string::npos);
  assert(client_configuration(p, "udp://home.example:11010").find("node.example") == std::string::npos);
  rejected = false; try { client_configuration(p, "udp://node:11010\nsecret=bad"); } catch (...) { rejected = true; } assert(rejected);
  auto empty = p; empty.peers.clear();
  rejected = false; try { client_configuration(empty); } catch (...) { rejected = true; } assert(rejected);
  // An invitation-only host keeps the nine-field profile older helpers read and stays unfiltered.
  assert(serialize(p).find("id=") == std::string::npos && server.find("acl_v1") == std::string::npos);
  assert(server.find("hostname") == std::string::npos);
  assert(exported.find("acl_v1") == std::string::npos);
  p.server = false;
  const auto client = toml(p);
  assert(client.find("ipv4 = \"10.213.91.0/24\"") != std::string::npos && client.find("dhcp = true") != std::string::npos);
  // No source-port allowlist: a host can bind that port for unsolicited connections.
  // Pinned EasyTier's outbound tuple tracking admits only actual return traffic.
  assert(client.find("name = \"beam_client\"\nchain_type = 1\nenabled = true\ndefault_action = 2\n") != std::string::npos);
  assert(client.find("[[acl.acl_v1.chains.rules]]") == std::string::npos);
  assert(client.find("source_ports") == std::string::npos);
  assert(client.find("\nports = ") == std::string::npos);
  p.server = true;

  // Typed Beam IDs: three groups of digits, an optional non-default port, nothing else.
  std::string digits; int port = 0;
  assert(parse_id("482 913 557", digits, port) && digits == "482913557" && port == 49000);
  assert(parse_id(" 482-913-557 ", digits, port) && digits == "482913557");
  assert(parse_id("482913557:47000", digits, port) && port == 47000);
  for (const auto &invalid : {"082 913 557", "48291355", "4829135570", "192.168.1.10", "beam.example", "482913557:80",
                              "482913557:99999", "482 913 557\nsecret=x", "482 913 557:"})
    assert(!parse_id(invalid, digits, port));
  assert(format_id("482913557", 49000) == "482 913 557" && format_id("482913557", 47000) == "482 913 557:47000");

  // An ID host: the profile stores the ID; the node hides the computer name and accepts only stream ports.
  auto shared = p; shared.id = "482913557";
  const auto stored = serialize(shared);
  assert(stored.find("\nid=482913557\n") != std::string::npos && parse(stored).id == "482913557");
  rejected = false; try { auto bad_id = shared; bad_id.id = "012345678"; serialize(bad_id); } catch (...) { rejected = true; } assert(rejected);
  rejected = false; try { parse(serialize(p) + "id=12345\n"); } catch (...) { rejected = true; } assert(rejected);
  rejected = false; try { parse(serialize(p) + "other=1\n"); } catch (...) { rejected = true; } assert(rejected);
  const auto host = toml(shared);
  assert(host.find("hostname = \"Beam\"\n[network_identity]") != std::string::npos);
  assert(host.find("name = \"beam_host\"\nchain_type = 1\nenabled = true\ndefault_action = 2\n") != std::string::npos);
  assert(host.find("protocol = 1\nports = [\"48995\", \"49000\", \"49021\"]\n") != std::string::npos);
  assert(host.find("protocol = 2\nports = [\"49009-49011\"]\n") != std::string::npos);
  assert(host.find("49001") == std::string::npos);
  const auto source_subnet = std::string("source_ips = [\"") + shared.subnet + "/24\"]\n";
  auto source_at = host.find(source_subnet);
  assert(source_at != std::string::npos);
  source_at = host.find(source_subnet, source_at + 1); assert(source_at != std::string::npos);
  source_at = host.find(source_subnet, source_at + 1); assert(source_at != std::string::npos);
  assert(host.find(source_subnet, source_at + 1) == std::string::npos); // TCP, UDP and ICMP all constrain the source.
  // ACL tables follow every top-level key and table, so they cannot capture other settings.
  assert(host.find("[[acl.acl_v1.chains]]") > host.find("p2p_only"));
  shared.port = 47000;
  assert(toml(shared).find("ports = [\"46995\", \"47000\", \"47021\"]") != std::string::npos);
  shared.server = false;
  assert(same_client_connection(shared, shared));
  for (int changed = 0; changed < 6; ++changed) {
    auto other = shared;
    switch (changed) {
      case 0: other.port = 49000; break;
      case 1: other.id.clear(); break;
      case 2: other.server = true; break;
      case 3: other.secret[0] = 'c'; break;
      case 4: other.network[5] = 'd'; break;
      case 5: other.subnet = "10.213.92.0"; break;
    }
    assert(!same_client_connection(other, shared));
  }
  assert(toml(shared).find("hostname = \"Beam-Client\"") != std::string::npos);
  const auto external_id = client_configuration(shared);
  assert(external_id.find("acl_v1") == std::string::npos);
  const auto hostname = external_id.find("hostname = ");
  assert(hostname != std::string::npos && external_id.find("hostname = ", hostname + 1) == std::string::npos);
  assert(external_id.find("hostname = \"Beam-Moonlight\"") != std::string::npos);
  std::cout << "EasyTier profile injection, port, routing, Beam ID, ACL and encryption policy checks passed\n";
}

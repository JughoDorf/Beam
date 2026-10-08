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
  p.server = false;
  const auto client = toml(p);
  assert(client.find("ipv4 = \"10.213.91.0/24\"") != std::string::npos && client.find("dhcp = true") != std::string::npos);
  std::cout << "EasyTier profile injection, port, routing and encryption policy checks passed\n";
}

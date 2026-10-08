#pragma once
#include <charconv>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace beam::easytier {
struct Profile {
  std::string network, secret, subnet, peers;
  int port = 49000, listen = 11010, rpc = 18788;
  bool server = true, direct_only = false;
};
inline int number(const std::string &s, int low, int high) {
  int value = 0;
  auto parsed = std::from_chars(s.data(), s.data() + s.size(), value);
  if (parsed.ec != std::errc() || parsed.ptr != s.data() + s.size() || value < low || value > high)
    throw std::invalid_argument("Invalid port or network address");
  return value;
}
inline std::vector<std::string> peers(const std::string &text) {
  if (text.size() > 2048) throw std::invalid_argument("Too many bootstrap addresses");
  std::vector<std::string> result;
  std::istringstream input(text);
  std::string uri;
  const std::regex format(R"(^(udp|tcp)://([A-Za-z0-9][A-Za-z0-9.-]{0,252}|\[[0-9A-Fa-f:]{2,45}\]):([0-9]{1,5})$)");
  while (input >> uri) {
    std::smatch match;
    if (!std::regex_match(uri, match, format)) throw std::invalid_argument("Use udp://host:port or tcp://host:port");
    number(match[3].str(), 1, 65535);
    result.push_back(uri);
    if (result.size() > 8) throw std::invalid_argument("At most eight bootstrap addresses are supported");
  }
  return result;
}
inline void validate(const Profile &p) {
  if (!std::regex_match(p.network, std::regex("^beam-[a-f0-9]{32}$")) ||
      !std::regex_match(p.secret, std::regex("^[a-f0-9]{64}$")))
    throw std::invalid_argument("Invalid Beam network invitation");
  std::smatch match;
  if (!std::regex_match(p.subnet, match, std::regex(R"(^10\.([0-9]{1,3})\.([0-9]{1,3})\.0$)")))
    throw std::invalid_argument("Expected a private Beam subnet");
  number(match[1], 0, 255); number(match[2], 0, 255);
  number(std::to_string(p.port), 1024, 65514);
  number(std::to_string(p.listen), 0, 65535);
  number(std::to_string(p.rpc), 1024, 65535);
  peers(p.peers);
}
inline std::string address(const Profile &p) {
  return p.subnet.substr(0, p.subnet.size() - 1) + "1:" + std::to_string(p.port);
}
inline std::string serialize(const Profile &p) {
  validate(p);
  std::string normalized;
  for (const auto &uri : peers(p.peers)) { if (!normalized.empty()) normalized += ' '; normalized += uri; }
  return "network=" + p.network + "\nsecret=" + p.secret + "\nsubnet=" + p.subnet +
    "\npeers=" + normalized + "\nport=" + std::to_string(p.port) + "\nlisten=" + std::to_string(p.listen) +
    "\nrpc=" + std::to_string(p.rpc) + "\nserver=" + (p.server ? "1" : "0") +
    "\ndirect_only=" + (p.direct_only ? "1" : "0") + "\n";
}
inline Profile parse(const std::string &text) {
  if (text.size() > 4096) throw std::invalid_argument("Profile too large");
  std::map<std::string, std::string> values;
  std::istringstream input(text);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    auto equal = line.find('=');
    if (equal == std::string::npos || !values.emplace(line.substr(0, equal), line.substr(equal + 1)).second)
      throw std::invalid_argument("Invalid or duplicate profile field");
  }
  if (values.size() != 9) throw std::invalid_argument("Invalid profile fields");
  Profile p;
  p.network = values.at("network"); p.secret = values.at("secret"); p.subnet = values.at("subnet"); p.peers = values.at("peers");
  p.port = number(values.at("port"), 1024, 65514); p.listen = number(values.at("listen"), 0, 65535);
  p.rpc = number(values.at("rpc"), 1024, 65535);
  p.server = number(values.at("server"), 0, 1); p.direct_only = number(values.at("direct_only"), 0, 1);
  validate(p); return p;
}
inline std::string toml(const Profile &p) {
  validate(p);
  const auto prefix = p.subnet.substr(0, p.subnet.size() - 1);
  std::string result = "instance_name = \"Beam\"\nipv4 = \"" + prefix + (p.server ? "1" : "0") +
    "/24\"\ndhcp = " + (p.server ? "false" : "true") + "\nlisteners = [\"udp://0.0.0.0:" + std::to_string(p.listen) +
    "\"]\n[network_identity]\nnetwork_name = \"" + p.network + "\"\nnetwork_secret = \"" + p.secret + "\"\n";
  for (const auto &uri : peers(p.peers)) result += "[[peer]]\nuri = \"" + uri + "\"\n";
  result += "[flags]\nenable_encryption = true\ndefault_protocol = \"udp\"\nmtu = 1380\n";
  result += std::string("dev_name = \"") + (p.server ? "BeamServer" : "BeamClient") + "\"\n";
  result += "relay_network_whitelist = \"\"\nenable_exit_node = false\naccept_dns = false\n";
  result += "enable_kcp_proxy = false\nenable_quic_proxy = false\nenable_udp_broadcast_relay = false\ndisable_upnp = true\n";
  result += std::string("p2p_only = ") + (p.direct_only ? "true\n" : "false\n");
  return result;
}
// An external EasyTier client joins the same network; it never adopts the
// server's static .1 address, management RPC, or routes for the whole internet.
inline std::string client_configuration(Profile p, const std::string &bootstrap = "") {
  if (!bootstrap.empty()) p.peers = bootstrap;
  if (peers(p.peers).empty()) throw std::invalid_argument("Specify common nodes or your reachable node address");
  p.server = false; p.listen = 0;
  auto result = toml(p);
  // The iOS importer treats any explicit IPv4 as static, even with DHCP true.
  // Let DHCP choose a free address from the server's advertised network.
  const auto static_address = result.find("ipv4 = ");
  result.erase(static_address, result.find('\n', static_address) - static_address + 1);
  result.insert(result.find("\n[network_identity]"), "\nroutes = [\"" + p.subnet + "/24\"]\nhostname = \"Beam-Moonlight\"");
  return "# Private Beam network. Import into EasyTier, then add " + address(p) +
    " in Moonlight and pair by PIN. Keep this file secret.\n" + result;
}
}

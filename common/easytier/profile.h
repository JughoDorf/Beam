#pragma once
#include <charconv>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace beam::easytier {
/// Default Beam server base port; a Beam ID names the port only when it differs.
constexpr int default_port = 49000;
struct Profile {
  std::string network, secret, subnet, peers;
  int port = default_port, listen = 11010, rpc = 18788;
  bool server = true, direct_only = false;
  /// Nine-digit Beam ID the network identity is derived from; empty for invitation-only networks.
  /// Anyone who knows the ID can join, so such networks only carry the Beam stream ports.
  std::string id;
};
inline int number(const std::string &s, int low, int high) {
  int value = 0;
  auto parsed = std::from_chars(s.data(), s.data() + s.size(), value);
  if (parsed.ec != std::errc() || parsed.ptr != s.data() + s.size() || value < low || value > high)
    throw std::invalid_argument("Invalid port or network address");
  return value;
}
inline std::vector<std::string> parse_peers(const std::string &text, size_t max_count, size_t max_bytes) {
  if (text.size() > max_bytes) throw std::invalid_argument("Too many bootstrap addresses");
  std::vector<std::string> result;
  std::istringstream input(text);
  std::string uri;
  const std::regex format(R"(^(udp|tcp)://([A-Za-z0-9][A-Za-z0-9.-]{0,252}|\[[0-9A-Fa-f:]{2,45}\]):([0-9]{1,5})$)");
  while (input >> uri) {
    std::smatch match;
    if (!std::regex_match(uri, match, format)) throw std::invalid_argument("Use udp://host:port or tcp://host:port");
    number(match[3].str(), 1, 65535);
    result.push_back(uri);
    if (result.size() > max_count) throw std::invalid_argument("Too many bootstrap addresses");
  }
  return result;
}
/// Active profiles stay small even when the downloadable catalog contains many candidates.
inline std::vector<std::string> peers(const std::string &text) {
  return parse_peers(text, 8, 2048);
}
/// Parses a typed Beam ID: "482 913 557", "482-913-557" or "482913557", optionally with ":port".
/// @return false for anything else, including host names and IP addresses.
inline bool parse_id(const std::string &text, std::string &digits, int &port) {
  std::smatch match;
  static const std::regex format(R"(^\s*([1-9][0-9]{2})[ -]?([0-9]{3})[ -]?([0-9]{3})(?::([0-9]{1,5}))?\s*$)");
  if (!std::regex_match(text, match, format)) return false;
  int value = default_port;
  if (match[4].matched) {
    try { value = number(match[4].str(), 1024, 65514); } catch (...) { return false; }
  }
  digits = match[1].str() + match[2].str() + match[3].str(); port = value;
  return true;
}
/// Formats a Beam ID for people: three groups of digits, plus the port when it is not the default.
inline std::string format_id(const std::string &digits, int port) {
  if (digits.size() != 9) return {};
  auto text = digits.substr(0, 3) + ' ' + digits.substr(3, 3) + ' ' + digits.substr(6, 3);
  return port == default_port ? text : text + ':' + std::to_string(port);
}
inline void validate(const Profile &p) {
  if (!std::regex_match(p.network, std::regex("^beam-[a-f0-9]{32}$")) ||
      !std::regex_match(p.secret, std::regex("^[a-f0-9]{64}$")))
    throw std::invalid_argument("Invalid Beam network invitation");
  if (!p.id.empty() && !std::regex_match(p.id, std::regex("^[1-9][0-9]{8}$")))
    throw std::invalid_argument("Invalid Beam ID");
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
/// An active tunnel may be reused only for the same client identity and host endpoint.
inline bool same_client_connection(const Profile &active, const Profile &requested) {
  return !active.server && !requested.server && active.network == requested.network &&
    active.secret == requested.secret && active.subnet == requested.subnet &&
    active.id == requested.id && active.port == requested.port;
}
inline std::string serialize(const Profile &p) {
  validate(p);
  std::string normalized;
  for (const auto &uri : peers(p.peers)) { if (!normalized.empty()) normalized += ' '; normalized += uri; }
  return "network=" + p.network + "\nsecret=" + p.secret + "\nsubnet=" + p.subnet +
    "\npeers=" + normalized + "\nport=" + std::to_string(p.port) + "\nlisten=" + std::to_string(p.listen) +
    "\nrpc=" + std::to_string(p.rpc) + "\nserver=" + (p.server ? "1" : "0") +
    "\ndirect_only=" + (p.direct_only ? "1" : "0") + "\n" + (p.id.empty() ? "" : "id=" + p.id + "\n");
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
  // Invitation-only profiles keep the nine fields older helpers read; ID profiles add one.
  if (values.size() != (values.count("id") ? 10u : 9u)) throw std::invalid_argument("Invalid profile fields");
  Profile p;
  p.network = values.at("network"); p.secret = values.at("secret"); p.subnet = values.at("subnet"); p.peers = values.at("peers");
  p.port = number(values.at("port"), 1024, 65514); p.listen = number(values.at("listen"), 0, 65535);
  p.rpc = number(values.at("rpc"), 1024, 65535);
  p.server = number(values.at("server"), 0, 1); p.direct_only = number(values.at("direct_only"), 0, 1);
  if (values.count("id")) p.id = values.at("id");
  validate(p); return p;
}
/// One EasyTier ACL rule. Ports are matched as destination (`ports`) or source (`source_ports`).
inline std::string acl_rule(const char *name, int priority, int protocol, const std::string &field,
                            const std::vector<std::string> &ports, const std::string &source = "", int source_prefix = 32) {
  std::string result = std::string("[[acl.acl_v1.chains.rules]]\nname = \"") + name + "\"\npriority = " +
    std::to_string(priority) + "\nenabled = true\naction = 1\nprotocol = " + std::to_string(protocol) + "\n";
  if (!ports.empty()) {
    result += field + " = [";
    for (size_t i = 0; i < ports.size(); ++i) result += (i ? ", \"" : "\"") + ports[i] + "\"";
    result += "]\n";
  }
  if (!source.empty()) result += "source_ips = [\"" + source + "/" + std::to_string(source_prefix) + "\"]\n";
  return result;
}
/// Inbound filter of this node. The Beam host accepts only the stream ports
/// (HTTPS, HTTP, RTSP; video, control, audio), never its web panel. A client
/// accepts only replies to connections it initiated. EasyTier 2.6.4 tracks
/// outbound tuples and permits their exact reverse tuples despite default Drop.
inline std::string acl(const Profile &p) {
  const std::vector<std::string> tcp {std::to_string(p.port - 5), std::to_string(p.port), std::to_string(p.port + 21)};
  const std::vector<std::string> udp {std::to_string(p.port + 9) + "-" + std::to_string(p.port + 11)};
  // Protocol numbers and actions follow EasyTier acl.proto: TCP 1, UDP 2, ICMP 3; Allow 1, Drop 2.
  std::string result = std::string("[[acl.acl_v1.chains]]\nname = \"") + (p.server ? "beam_host" : "beam_client") +
    "\"\nchain_type = 1\nenabled = true\ndefault_action = 2\n";
  if (p.server) {
    // A stranger may choose its own static IP. Accept only this ID subnet, which
    // the server marks for mandatory stream encryption.
    result += acl_rule("beam_stream_tcp", 300, 1, "ports", tcp, p.subnet, 24);
    result += acl_rule("beam_stream_udp", 200, 2, "ports", udp, p.subnet, 24);
    result += acl_rule("ping", 100, 3, "ports", {}, p.subnet, 24);
  }
  return result;
}
inline std::string toml(const Profile &p, bool filtered = true, const char *hostname = nullptr) {
  validate(p);
  const auto prefix = p.subnet.substr(0, p.subnet.size() - 1);
  std::string result = "instance_name = \"Beam\"\nipv4 = \"" + prefix + (p.server ? "1" : "0") +
    "/24\"\ndhcp = " + (p.server ? "false" : "true") + "\nlisteners = [\"udp://0.0.0.0:" + std::to_string(p.listen) + "\"]\n";
  // Members of an ID network are strangers to each other: hide computer names.
  if (hostname || !p.id.empty()) result += std::string("hostname = \"") +
    (hostname ? hostname : (p.server ? "Beam" : "Beam-Client")) + "\"\n";
  result += "[network_identity]\nnetwork_name = \"" + p.network + "\"\nnetwork_secret = \"" + p.secret + "\"\n";
  for (const auto &uri : peers(p.peers)) result += "[[peer]]\nuri = \"" + uri + "\"\n";
  result += "[flags]\nenable_encryption = true\ndefault_protocol = \"udp\"\nmtu = 1380\n";
  // Form direct links proactively; shortest-hop routing prefers P2P over a relay.
  // Keep relay fallback unless the owner explicitly selected direct_only.
  result += "disable_p2p = false\nlazy_p2p = false\nneed_p2p = true\nlatency_first = false\n";
  result += std::string("dev_name = \"") + (p.server ? "BeamServer" : "BeamClient") + "\"\n";
  result += "relay_network_whitelist = \"\"\nenable_exit_node = false\naccept_dns = false\n";
  result += "enable_kcp_proxy = false\nenable_quic_proxy = false\nenable_udp_broadcast_relay = false\ndisable_upnp = true\n";
  result += std::string("p2p_only = ") + (p.direct_only ? "true\n" : "false\n");
  // The host filters only when anyone with the ID may join; Beam clients always filter.
  if (filtered && (!p.server || !p.id.empty())) result += acl(p);
  return result;
}
// An external EasyTier client joins the same network; it never adopts the
// server's static .1 address, management RPC, or routes for the whole internet.
inline std::string client_configuration(Profile p, const std::string &bootstrap = "") {
  if (!bootstrap.empty()) p.peers = bootstrap;
  if (peers(p.peers).empty()) throw std::invalid_argument("Specify common nodes or your reachable node address");
  p.server = false; p.listen = 0;
  // Third-party EasyTier apps may not read ACL tables; they keep the previous configuration.
  auto result = toml(p, false, "Beam-Moonlight");
  // The iOS importer treats any explicit IPv4 as static, even with DHCP true.
  // Let DHCP choose a free address from the server's advertised network.
  const auto static_address = result.find("ipv4 = ");
  result.erase(static_address, result.find('\n', static_address) - static_address + 1);
  result.insert(result.find("\n[network_identity]"), "\nroutes = [\"" + p.subnet + "/24\"]");
  return "# Private Beam network. Import into EasyTier, then add " + address(p) +
    " in Moonlight and pair by PIN. Keep this file secret.\n" + result;
}
}

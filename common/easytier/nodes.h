#pragma once
#include "profile.h"
#include <algorithm>
#include <cctype>

namespace beam::easytier {
constexpr size_t catalog_limit = 256;
constexpr size_t catalog_bytes = 65536;
// A common pool is sent in the invitation; clients must not pick a separate pool.
inline std::string fallback_nodes() {
  return "tcp://easytier.weiai.org.cn:11010\n"
         "tcp://225284.xyz:11010\n"
         "tcp://us01.225284.xyz:11010\n"
         "udp://us01.225284.xyz:11010\n"
         "tcp://easytier-us.slarker.me:11010\n"
         "tcp://dreamlife.indevs.in:11010";
}
inline std::string normalize_nodes(const std::string &text) {
  std::vector<std::string> unique;
  for (const auto &uri : peers(text))
    if (std::find(unique.begin(), unique.end(), uri) == unique.end()) unique.push_back(uri);
  std::string result;
  for (const auto &uri : unique) { if (!result.empty()) result += '\n'; result += uri; }
  return result;
}
inline std::string catalog_nodes(const std::string &text) {
  const auto entries = parse_peers(text, catalog_limit, catalog_bytes);
  if (entries.empty()) throw std::invalid_argument("Empty public node catalog");
  std::vector<std::string> unique;
  std::string result;
  for (const auto &uri : entries) {
    const auto begin = uri.find("://") + 3, end = uri.rfind(':');
    auto host = uri.substr(begin, end - begin);
    std::transform(host.begin(), host.end(), host.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    // Public catalogs may not introduce local-only destinations. Manual peers
    // are still supported by the original profile parser.
    if (host.find('.') == std::string::npos || host == "localhost" ||
        (host.size() >= 6 && host.compare(host.size() - 6, 6, ".local") == 0))
      throw std::invalid_argument("Expected a public hostname");
    if (std::regex_match(host, std::regex(R"(^[0-9.]+$)")))
      throw std::invalid_argument("Public catalog uses hostnames, not private IP literals");
    // Reject empty DNS labels and invalid label boundaries before any connection.
    std::istringstream labels(host); std::string label;
    if (host.back() == '.') throw std::invalid_argument("Invalid public hostname");
    while (std::getline(labels, label, '.'))
      if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-')
        throw std::invalid_argument("Invalid public hostname");
    const auto normalized = uri.substr(0, begin) + host + uri.substr(end);
    if (std::find(unique.begin(), unique.end(), normalized) == unique.end()) {
      unique.push_back(normalized);
      if (!result.empty()) result += '\n';
      result += normalized;
    }
  }
  return result;
}
inline std::string node_candidates(const std::string &catalog) {
  const auto current = parse_peers(catalog_nodes(catalog), catalog_limit, catalog_bytes);
  const auto fallback = peers(fallback_nodes());
  // Both sides use the same ordered shortlist. Retain all legacy anchors so
  // an updated catalog can still discover a host configured with an older list.
  // New entries use the remaining slots, with distinct hostnames instead of several
  // protocols/ports pointing at the same machine. Catalog order is maintained by us.
  const auto host_of = [](const std::string &uri) {
    const auto begin = uri.find("://") + 3;
    return uri.substr(begin, uri.rfind(':') - begin);
  };
  std::vector<std::string> result, hosts;
  for (const auto &uri : fallback) hosts.push_back(host_of(uri));
  for (const auto &uri : current) {
    const auto host = host_of(uri);
    if (result.size() == 8 - fallback.size()) break;
    if (std::find(hosts.begin(), hosts.end(), host) != hosts.end()) continue;
    result.push_back(uri); hosts.push_back(host);
  }
  for (const auto &uri : fallback) result.push_back(uri);
  std::string text;
  for (const auto &uri : result) { if (!text.empty()) text += '\n'; text += uri; }
  return text;
}
inline std::string probe_toml(const std::string &uri, const std::string &nonce, const std::string &secret) {
  Profile p; p.network = "beam-" + nonce; p.secret = secret; p.subnet = "10.213.91.0"; p.peers = uri;
  validate(p);
  if (peers(uri).size() != 1) throw std::invalid_argument("Probe exactly one node");
  return "instance_name = \"BeamNodeCheck\"\nhostname = \"BeamNodeCheck\"\ndhcp = false\nlisteners = []\n"
    "[network_identity]\nnetwork_name = \"" + p.network + "\"\nnetwork_secret = \"" + p.secret + "\"\n"
    "[[peer]]\nuri = \"" + uri + "\"\n[flags]\nno_tun = true\ndisable_p2p = true\n"
    "disable_udp_hole_punching = true\ndisable_tcp_hole_punching = true\ndisable_upnp = true\n"
    "relay_network_whitelist = \"\"\nenable_exit_node = false\naccept_dns = false\n";
}
}

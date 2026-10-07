#pragma once
#include "profile.h"
#include <algorithm>
#include <cctype>

namespace beam::easytier {
// A common pool is sent in the invitation; clients must not pick a separate pool.
inline std::string fallback_nodes() {
  return "tcp://easytier.weiai.org.cn:11010\n"
         "tcp://225284.xyz:11010\n"
         "tcp://us01.225284.xyz:11010\n"
         "udp://us01.225284.xyz:11010\n"
         "tcp://easytier-us.slarker.me:11010";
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
  const auto result = normalize_nodes(text);
  if (peers(result).empty()) throw std::invalid_argument("Empty public node catalog");
  for (const auto &uri : peers(result)) {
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
  }
  return result;
}
inline std::string node_candidates(const std::string &catalog) {
  const auto current = peers(catalog_nodes(catalog));
  // Reserve room for fallback addresses even when a valid catalog is stale.
  std::vector<std::string> result(current.begin(), current.begin() + std::min(size_t(3), current.size()));
  for (const auto &uri : peers(fallback_nodes()))
    if (result.size() < 8 && std::find(result.begin(), result.end(), uri) == result.end()) result.push_back(uri);
  for (const auto &uri : current)
    if (result.size() < 8 && std::find(result.begin(), result.end(), uri) == result.end()) result.push_back(uri);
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

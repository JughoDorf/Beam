#include "nodes_windows.h"
#include <iostream>
using namespace beam::easytier;
static void check(bool okay) { if (!okay) throw std::runtime_error("Catalog cache check failed"); }
int main() {
  const auto root = fs::temp_directory_path() / ("beam-catalog-test-" + random_hex(8));
  check(fs::create_directory(root));
  const auto cache = root / "catalog.txt";
  try {
    const auto fresh = cached_node_catalog(cache, [] { return "tcp://NODE.example:11010"; });
    check(fresh == "tcp://node.example:11010" && read(cache) == fresh);
    const auto offline = [] () -> std::string { throw std::runtime_error("offline"); };
    check(cached_node_catalog(cache, offline) == fresh);
    check(cached_node_catalog(cache, [] { return "tcp://localhost:11010"; }) == fresh);
    check(read(cache) == fresh); // Invalid remote content never replaces the last good cache.
    write(cache, "tcp://192.168.1.1:11010");
    bool rejected = false;
    try { cached_node_catalog(cache, offline); } catch (...) { rejected = true; }
    check(rejected); // Corrupt/local-only cached endpoints are never used.
    check(cached_node_catalog(cache, [] { return "udp://new.example:11010"; }) == "udp://new.example:11010");
    check(read(cache) == "udp://new.example:11010");
    fs::remove_all(root);
    std::cout << "PASS: offline catalog cache, remote validation, invalid-cache rejection and recovery\n";
  } catch (...) { fs::remove_all(root); throw; }
}

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "module_location.h"
#include <cassert>
#include <fstream>
#include <iostream>
int main(int argc, char** argv) {
  assert(argc == 2);
  namespace fs = std::filesystem;
  const fs::path root(argv[1]);
  assert(!fs::exists(root));
  fs::create_directories(root / "Server/easytier");
  fs::create_directories(root / "Client/easytier");
  fs::create_directories(root / "Connect");
  const auto touch = [](const fs::path& path) { std::ofstream(path) << "fixture"; };
  using beam::easytier::resolve_module;
  assert(resolve_module(root / "Server") == root / "Server/easytier");
  touch(root / "Server/easytier/beam-easytier-host.exe");
  assert(resolve_module(root / "Client", true) == root / "Server/easytier");
  touch(root / "Client/easytier/beam-easytier-host.exe");
  assert(resolve_module(root / "Client", true) == root / "Client/easytier");
  touch(root / "Connect/beam-easytier-host.exe"); // Partial new copy must not hide the legacy copy.
  assert(resolve_module(root / "Client", true) == root / "Client/easytier");
  touch(root / "Connect/manifest.json");
  assert(resolve_module(root / "Client", true) == root / "Client/easytier");
  for (const auto* name : {"easytier-core.exe", "easytier-cli.exe", "wintun.dll", "WinDivert64.sys"}) touch(root / "Connect" / name);
  assert(resolve_module(root / "Client", true) == root / "Connect");
  assert(resolve_module(root / "Server") == root / "Connect");
  std::cout << "PASS: shared, legacy, client-only, portable and incomplete shared payload resolution\n";
}

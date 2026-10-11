// Prints the EasyTier configuration Beam generates for an ID network; used by test_id_network.py.
// Usage: test_id_toml <id> <host|client> <peers> <port> <listen>
#include "runtime_windows.h"
#include <iostream>
using namespace beam::easytier;
static std::string narrow(const wchar_t *text) { std::wstring w(text); return std::string(w.begin(), w.end()); }
int wmain(int argc, wchar_t **argv) {
  if (argc != 6) return 2;
  try {
    Profile p; p.id = narrow(argv[1]); p.server = std::wstring(argv[2]) == L"host"; p.peers = narrow(argv[3]);
    p.port = std::stoi(narrow(argv[4])); p.listen = std::stoi(narrow(argv[5]));
    derive_identity(p);
    std::cout << (std::wstring(argv[2]) == L"external" ? client_configuration(p) : toml(p));
    return 0;
  } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}

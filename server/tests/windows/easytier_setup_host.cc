// Test-only helper for API orchestration. Never creates a TUN or starts a core.
// It can operate only inside a disposable C:/Temp/beam2-* test directory.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <string>
namespace fs = std::filesystem;
static void write(const fs::path &file, const std::string &value) { std::ofstream(file, std::ios::binary) << value; }
int wmain(int count, wchar_t **args) {
  const bool checking = count == 4 && std::wstring(args[1]) == L"--check-nodes";
  if ((!checking && count != 3) || (checking && count != 4)) return 2;
  const auto directory = checking ? fs::path(args[2]) : fs::path(args[1]).parent_path();
  const auto path = fs::absolute(directory).lexically_normal().generic_wstring();
  if (path.find(L"C:/Temp/beam2-") != 0 || path.find(L"..") != std::wstring::npos) return 3;
  HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, std::stoul(args[count - 1]));
  if (!parent) return 4;
  HANDLE lock = CreateFileW((directory / "host.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
  if (lock == INVALID_HANDLE_VALUE) { CloseHandle(parent); return 5; }
  auto stopped = [&] { return fs::exists(directory/"stop") || WaitForSingleObject(parent, 0) != WAIT_TIMEOUT; };
  if (checking) {
    for (int i = 0; i < 40 && !stopped(); ++i) Sleep(50);
    const bool fail = fs::exists(directory.parent_path()/"fixture-no-nodes");
    if (stopped()) write(directory/"result.json", "{\"checking\":false,\"error\":\"cancelled\"}");
    else if (fail) write(directory/"result.json", "{\"checking\":false,\"nodes\":[]}");
    else write(directory/"result.json", R"({"checking":false,"nodes":[{"uri":"tcp://slow.example:11010","reachable":true,"latency_ms":150},{"uri":"udp://unknown.example:11010","reachable":true,"latency_ms":0},{"uri":"udp://dead.example:11010","reachable":false,"latency_ms":1},{"uri":"udp://fast.example:11010","reachable":true,"latency_ms":12},{"uri":"tcp://backup.example:11010","reachable":true,"latency_ms":30}]})");
  } else {
    const bool fail = fs::exists(directory/"fixture-runtime-fail");
    write(directory/"status.json", fail ? "{\"ready\":false,\"error\":\"fixture_runtime_failed\"}" : "{\"ready\":true,\"peers\":[]}");
    write(directory/"network-info.json", R"({"config":"private-fixture-config","hostname":"private-fixture-name","stun_info":{"public_ip":["8.8.8.8","8.8.8.8","2001:4860:4860::8888","127.0.0.1","invalid",42]}})");
    for (int i = 0; i < 1200 && !stopped(); ++i) Sleep(50);
  }
  CloseHandle(lock); CloseHandle(parent); return 0;
}

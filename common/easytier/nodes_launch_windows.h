#pragma once
#ifdef _WIN32
#include "runtime_windows.h"
#include "nodes.h"
#include <chrono>

namespace beam::easytier {
inline fs::path node_check_directory(const fs::path &directory) { return directory / "node-check"; }
inline bool node_check_busy(const fs::path &directory) {
  const auto check = node_check_directory(directory), file = check / "result.json";
  if (active(check)) return true;
  std::error_code error;
  const auto timestamp = fs::last_write_time(file, error);
  return !error && fs::file_time_type::clock::now() - timestamp < std::chrono::seconds(5) &&
    read(file, 65536).find("\"checking\":true") != std::string::npos;
}
inline void launch_node_check(const fs::path &module, const fs::path &directory, const std::string &nodes) {
  if (active(directory)) throw std::invalid_argument("Disconnect EasyTier before checking nodes");
  const auto check = node_check_directory(directory);
  if (node_check_busy(directory)) throw std::invalid_argument("A node check is already running");
  if (module.empty() || !fs::is_regular_file(module / "beam-easytier-host.exe")) throw std::invalid_argument("Install the updated EasyTier module");
  const auto normalized = normalize_nodes(nodes);
  private_directory(check);
  std::error_code ignored; fs::remove(check / "stop", ignored);
  write(check / "request.txt", normalized);
  write(check / "result.json", "{\"checking\":true}");
  const auto arguments = L"--check-nodes " + quote(check.wstring()) + L" " + std::to_wstring(GetCurrentProcessId());
  // This probe never creates a TUN device and does not need elevation.
  SHELLEXECUTEINFOW launch_info {}; launch_info.cbSize = sizeof launch_info;
  launch_info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
  const auto file = (module / "beam-easytier-host.exe").wstring(), cwd = module.wstring();
  launch_info.lpVerb = L"open"; launch_info.lpFile = file.c_str(); launch_info.lpParameters = arguments.c_str();
  launch_info.lpDirectory = cwd.c_str(); launch_info.nShow = SW_HIDE;
  if (!ShellExecuteExW(&launch_info)) {
    write(check / "result.json", "{\"checking\":false,\"error\":\"launch_failed\"}");
    throw std::runtime_error("Cannot start the EasyTier node check");
  }
  Handle process(launch_info.hProcess);
}
inline std::string node_check_result(const fs::path &directory) {
  const auto check = node_check_directory(directory), file = check / "result.json";
  auto value = read(file, 65536);
  std::error_code error;
  const auto timestamp = fs::last_write_time(file, error);
  // A missing/old helper must not leave the UI waiting forever.
  if (!error && !active(check) && fs::file_time_type::clock::now() - timestamp > std::chrono::seconds(5) &&
      value.find("\"checking\":true") != std::string::npos)
    return "{\"checking\":false,\"error\":\"update_module\"}";
  return value;
}
}
#endif

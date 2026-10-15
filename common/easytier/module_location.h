#pragma once
#include <filesystem>

namespace beam::easytier {
/** Shared installed payload, with legacy/portable layouts kept compatible. */
inline std::filesystem::path resolve_module(const std::filesystem::path& component, bool client = false) {
  const auto shared = component.parent_path() / "Connect";
  if (std::filesystem::is_regular_file(shared / "beam-easytier-host.exe") &&
      std::filesystem::is_regular_file(shared / "manifest.json") &&
      std::filesystem::is_regular_file(shared / "easytier-core.exe") &&
      std::filesystem::is_regular_file(shared / "easytier-cli.exe") &&
      std::filesystem::is_regular_file(shared / "wintun.dll") &&
      std::filesystem::is_regular_file(shared / "WinDivert64.sys")) return shared;
  const auto own = component / "easytier";
  if (std::filesystem::is_regular_file(own / "beam-easytier-host.exe")) return own;
  const auto server = component.parent_path() / "Server" / "easytier";
  if (client && std::filesystem::is_regular_file(server / "beam-easytier-host.exe")) return server;
  return own;
}
}

#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include "nodes_launch_windows.h"
#include <winhttp.h>
#include <future>
#include <thread>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")

namespace beam::easytier {
struct InternetHandle {
  HINTERNET value;
  ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
};
inline std::string download_node_catalog_online() {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  InternetHandle session {WinHttpOpen(L"Beam node catalog/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
  if (!session.value) throw std::runtime_error("catalog_unavailable");
  WinHttpSetTimeouts(session.value, 2000, 2000, 2000, 2000);
  InternetHandle connection {WinHttpConnect(session.value, L"jughodorf.github.io", INTERNET_DEFAULT_HTTPS_PORT, 0)};
  InternetHandle request {connection.value ? WinHttpOpenRequest(connection.value, L"GET",
    L"/beam-site/easytier-nodes.txt", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr};
  DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
  if (!request.value || !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled) ||
      !WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(request.value, nullptr)) throw std::runtime_error("catalog_unavailable");
  DWORD status = 0, size = sizeof status;
  if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
      WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) || status != 200)
    throw std::runtime_error("catalog_unavailable");
  std::string body; char buffer[4096]; DWORD received = 0;
  for (;;) {
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("catalog_unavailable");
    if (!WinHttpReadData(request.value, buffer, sizeof buffer, &received)) throw std::runtime_error("catalog_unavailable");
    if (!received) break;
    body.append(buffer, received);
    if (body.size() > catalog_bytes) throw std::runtime_error("catalog_too_large");
  }
  return catalog_nodes(body);
}
/// Keep the last validated catalog when the site is temporarily unavailable.
/// No background refresh changes the bootstrap pool of a running stream.
template<class Fetch> inline std::string cached_node_catalog(const fs::path &cache, Fetch fetch) {
  try {
    const auto catalog = catalog_nodes(fetch());
    if (!cache.empty()) {
      try { private_directory(cache.parent_path()); write(cache, catalog); } catch (...) {}
    }
    return catalog;
  } catch (...) {
    if (!cache.empty()) {
      try { return catalog_nodes(read(cache, catalog_bytes)); } catch (...) {}
    }
    throw;
  }
}
inline std::string download_node_catalog(const fs::path &cache = {}) {
  return cached_node_catalog(cache, [] { return download_node_catalog_online(); });
}
inline unsigned short probe_port() {
  const auto socket_handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (socket_handle == INVALID_SOCKET) throw std::runtime_error("probe_rpc_unavailable");
  sockaddr_in address {}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int size = sizeof address;
  const bool okay = bind(socket_handle, reinterpret_cast<sockaddr*>(&address), size) == 0 &&
                    getsockname(socket_handle, reinterpret_cast<sockaddr*>(&address), &size) == 0;
  closesocket(socket_handle);
  if (!okay) throw std::runtime_error("probe_rpc_unavailable");
  return ntohs(address.sin_port);
}
struct NodeResult { std::string uri, error; bool reachable = false; double latency = 0; };
inline NodeResult probe_node(const fs::path &module, const fs::path &check, const std::string &uri, int index, HANDLE parent) {
  NodeResult result {uri, "connection_timeout"};
  const auto folder = check / std::to_string(index);
  try {
    fs::create_directories(folder);
    write(folder / "probe.toml", probe_toml(uri, random_hex(16), random_hex(32)));
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits))
      throw std::runtime_error("probe_failed");
    const auto rpc = L"127.0.0.1:" + std::to_wstring(probe_port());
    Handle core(spawn(module / "easytier-core.exe", L"--disable-env-parsing --no-listener --config-file " +
                      quote((folder / "probe.toml").wstring()) + L" --rpc-portal " + rpc, job.value));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(7);
    while (std::chrono::steady_clock::now() < deadline && !fs::exists(check / "stop") && WaitForSingleObject(parent, 0) == WAIT_TIMEOUT &&
           WaitForSingleObject(core.value, 0) == WAIT_TIMEOUT) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      SECURITY_ATTRIBUTES attributes {sizeof(attributes), nullptr, TRUE};
      Handle output(CreateFileW((folder / "peer.tmp").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &attributes, CREATE_ALWAYS, 0, nullptr));
      Handle cli(spawn(module / "easytier-cli.exe", L"--rpc-portal " + rpc +
                       L" --instance-name BeamNodeCheck --output json peer", job.value, output.value));
      if (WaitForSingleObject(cli.value, 1000) != WAIT_OBJECT_0) {
        TerminateProcess(cli.value, 1);
        if (WaitForSingleObject(cli.value, 1000) != WAIT_OBJECT_0) throw std::runtime_error("probe_failed");
        continue;
      }
      DWORD code = 1; GetExitCodeProcess(cli.value, &code);
      const auto info = code == 0 ? read(folder / "peer.tmp") : "";
      if (!std::regex_search(info, std::regex(R"("cost"\s*:\s*"p2p")"))) continue;
      result.reachable = true; result.error.clear();
      std::smatch match;
      if (std::regex_search(info, match, std::regex(R"rx("lat_ms"\s*:\s*"([0-9]+(?:\.[0-9]+)?)")rx")))
        result.latency = std::stod(match[1].str());
      // A handshake may be visible before EasyTier has its first latency sample.
      // Keep polling within the same seven-second budget instead of ranking a
      // newly connected node as "0 ms". Unknown latency remains unknown.
      if (result.latency > 0) break;
    }
  } catch (...) { result.error = "probe_failed"; }
  // No real Beam identity is used; remove the temporary random probe key.
  std::error_code ignored; fs::remove(folder / "probe.toml", ignored);
  return result;
}
inline std::string node_result_json(const std::vector<NodeResult> &nodes, const std::string &source, bool checking) {
  std::string json = "{\"checking\":" + std::string(checking ? "true" : "false") + ",\"source\":\"" + source + "\",\"nodes\":[";
  std::string recommended;
  for (size_t i = 0; i < nodes.size(); ++i) {
    const auto &node = nodes[i]; if (i) json += ',';
    json += "{\"uri\":\"" + node.uri + "\",\"reachable\":" + (node.reachable ? "true" : "false") +
            ",\"latency_ms\":" + std::to_string(node.latency) + ",\"error\":\"" + node.error + "\"}";
    if (node.reachable) { if (!recommended.empty()) recommended += ' '; recommended += node.uri; }
  }
  return json + "],\"recommended\":\"" + recommended + "\"}";
}
inline int check_nodes(const fs::path &check, int parent_id) {
  try {
    Handle lock(CreateFileW((check / "host.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr));
    if (lock.value == INVALID_HANDLE_VALUE) return 3;
    Handle parent(OpenProcess(SYNCHRONIZE, FALSE, parent_id));
    if (!parent.value) throw std::runtime_error("parent_unavailable");
    const auto module = executable_directory();
    if (!module_verified(module)) throw std::runtime_error("module_unavailable");
    WSADATA winsock {}; if (WSAStartup(MAKEWORD(2,2), &winsock)) throw std::runtime_error("probe_failed");
    struct Cleanup { ~Cleanup() { WSACleanup(); } } cleanup;
    auto list = normalize_nodes(read(check / "request.txt", 2048));
    std::string source = "invitation";
    if (list.empty()) {
      try { list = node_candidates(download_node_catalog(check.parent_path() / "node-catalog.txt")); source = "catalog"; }
      catch (...) { list = fallback_nodes(); source = "fallback"; }
    }
    const auto candidates = peers(list);
    std::vector<NodeResult> results;
    // At most two isolated cores at a time, only during explicit setup.
    for (size_t i = 0; i < candidates.size() && !fs::exists(check / "stop") && WaitForSingleObject(parent.value, 0) == WAIT_TIMEOUT; i += 2) {
      std::vector<std::future<NodeResult>> batch;
      for (size_t j = i; j < std::min(i + 2, candidates.size()); ++j)
        batch.push_back(std::async(std::launch::async, [&, j] { return probe_node(module, check, candidates[j], int(j), parent.value); }));
      for (auto &future : batch) results.push_back(future.get());
      write(check / "result.json", node_result_json(results, source, true));
    }
    write(check / "result.json", node_result_json(results, source, false));
    return 0;
  } catch (...) {
    try { write(check / "result.json", "{\"checking\":false,\"error\":\"probe_failed\"}"); } catch (...) {}
    return 1;
  }
}
}
#endif

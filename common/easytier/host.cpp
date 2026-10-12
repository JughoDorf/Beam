#include "nodes_windows.h"
#include "startup.h"
#include "status_poll.h"
#include <chrono>
#include <thread>

using namespace beam::easytier;
int wmain(int argc, wchar_t **argv) {
  if (argc == 4 && std::wstring(argv[1]) == L"--check-nodes") {
    try { return check_nodes(fs::path(argv[2]), number(std::string(argv[3], argv[3] + wcslen(argv[3])), 1, INT_MAX)); }
    catch (...) { return 2; }
  }
  if (argc != 3) return 2;
  const fs::path directory = fs::path(argv[1]).parent_path();
  try {
    Handle lock(CreateFileW((directory / "host.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr));
    if (lock.value == INVALID_HANDLE_VALUE) return 3;
    const auto profile = parse(read(directory / "profile", 4096));
    Handle parent(OpenProcess(SYNCHRONIZE, FALSE, number(std::string(argv[2], argv[2] + wcslen(argv[2])), 1, INT_MAX)));
    if (!parent.value) throw std::runtime_error("Cannot track Beam lifetime");
    const auto module = executable_directory();
    if (!module_verified(module)) throw std::runtime_error("EasyTier module checksum mismatch");
    write(directory / "core.toml", toml(profile));
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits))
      throw std::runtime_error("Cannot create EasyTier job");
    const auto rpc = L"127.0.0.1:" + std::to_wstring(profile.rpc);
    if (WaitForSingleObject(parent.value, 0) != WAIT_TIMEOUT || fs::exists(directory / "stop")) return 0;
    write(directory / "status.json", "{\"running\":true,\"ready\":false}");
    write(directory / "network-info.json", "{}");
    Handle core(spawn(module / "easytier-core.exe", L"--disable-env-parsing --config-file " + quote((directory / "core.toml").wstring()) + L" --rpc-portal " + rpc, job.value));
    StartupDeadline startup(profile.server);
    StatusPoll status_poll;
    auto network_info_due = std::chrono::steady_clock::time_point::min();
    const HANDLE lifetime[] = {parent.value, core.value};
    while (WaitForSingleObject(parent.value, 0) == WAIT_TIMEOUT && !fs::exists(directory / "stop")) {
      if (WaitForSingleObject(core.value, 0) != WAIT_TIMEOUT) {
        write(directory / "status.json", "{\"running\":false,\"error\":\"EasyTier stopped. Check administrator rights and virtual adapter availability.\"}");
        return 4;
      }
      if (!status_poll.due(status_observed(directory))) {
        // Wake immediately if the parent or core exits; check a stop/UI request at most once a second.
        WaitForMultipleObjects(2, lifetime, FALSE, 1000);
        continue;
      }
      SECURITY_ATTRIBUTES attributes {sizeof(attributes), nullptr, TRUE};
      Handle output(CreateFileW((directory / "peer.tmp").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &attributes, CREATE_ALWAYS, 0, nullptr));
      Handle cli(spawn(module / "easytier-cli.exe", L"--rpc-portal " + rpc + L" --instance-name Beam --output json peer", job.value, output.value, BELOW_NORMAL_PRIORITY_CLASS));
      const bool queried = WaitForSingleObject(cli.value, 2500) == WAIT_OBJECT_0;
      if (!queried) {
        TerminateProcess(cli.value, 1);
        // TerminateProcess is asynchronous. Release the writer before opening
        // peer.tmp again on the next poll.
        if (WaitForSingleObject(cli.value, 2500) != WAIT_OBJECT_0)
          throw std::runtime_error("Cannot stop EasyTier status query");
      }
      DWORD code = 1; GetExitCodeProcess(cli.value, &code);
      const auto info = queried && code == 0 ? read(directory / "peer.tmp") : "null";
      const bool ready = info != "null" && adapter_ready(info, profile.subnet);
      // A client may need time to reach its bootstrap node before DHCP completes.
      if (startup.expired(ready)) {
        write(directory / "status.json", "{\"running\":false,\"error\":\"Virtual adapter unavailable or local RPC port busy. Check administrator rights.\"}"); return 5;
      }
      write(directory / "status.json", "{\"running\":true,\"ready\":" + std::string(ready ? "true" : "false") + ",\"peers\":" + info + "}");
      status_poll.completed(ready);
      // Reuse EasyTier's STUN observation, never a separate public-IP service.
      // Only an open interface requests it; no extra CLI polling when it is hidden.
      if (status_observed(directory) && std::chrono::steady_clock::now() >= network_info_due) {
        network_info_due = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        try {
          Handle node_output(CreateFileW((directory / "node.tmp").c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            &attributes, CREATE_ALWAYS, 0, nullptr));
          Handle node(spawn(module / "easytier-cli.exe", L"--rpc-portal " + rpc +
            L" --instance-name Beam --output json node info", job.value, node_output.value, BELOW_NORMAL_PRIORITY_CLASS));
          const bool done = WaitForSingleObject(node.value, 2500) == WAIT_OBJECT_0;
          if (!done) { TerminateProcess(node.value, 1); WaitForSingleObject(node.value, 2500); }
          DWORD node_code = 1; GetExitCodeProcess(node.value, &node_code);
          // Pinned read-only RPC strips the private configuration. Consumers project
          // only validated STUN IP addresses, never the node object into their API.
          write(directory / "network-info.json", done && node_code == 0 ? read(directory / "node.tmp", 65536) : "{}");
        } catch (...) {
          // Optional address diagnostics must never stop a working tunnel.
          try { write(directory / "network-info.json", "{}"); } catch (...) {}
        }
      }
    }
    write(directory / "status.json", "{\"running\":false}");
    return 0;
  } catch (...) {
    try { write(directory / "status.json", "{\"running\":false,\"error\":\"Cannot start EasyTier. Check the module, profile and administrator rights.\"}"); } catch (...) {}
    return 1;
  }
}

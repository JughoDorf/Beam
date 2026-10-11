#include "runtime_windows.h"
#include <atomic>
#include <thread>
#include <iostream>
using namespace beam::easytier;
static void check(bool okay) { if (!okay) throw std::runtime_error("EasyTier Windows runtime check failed"); }
int wmain(int argc, wchar_t **argv) {
  if (argc == 2 && std::wstring(argv[1]) == L"--child") { Sleep(10000); return 0; }
  wchar_t temporary[MAX_PATH]; check(GetTempPathW(MAX_PATH, temporary) != 0);
  const auto root = fs::path(temporary) / (L"beam-easytier-policy-" + std::to_wstring(GetCurrentProcessId()));
  check(fs::create_directory(root));
  const char *phase = "credential directory";
  try {
    private_directory(root);
    phase = "concurrent state";
    const auto status = root / "status.json";
    const std::string a(8192, 'A'), b(8192, 'B'); write(status, a);
    std::atomic<bool> failed = false, finished = false;
    std::vector<std::thread> readers;
    for (int i = 0; i < 3; ++i) readers.emplace_back([&] {
      try { while (!finished) { const auto value = read(status); if (value != a && value != b) failed = true; } }
      catch (...) { failed = true; }
    });
    std::exception_ptr writer_error;
    try { for (int i = 0; i < 100; ++i) write(status, i % 2 ? a : b); }
    catch (...) { writer_error = std::current_exception(); }
    finished = true; for (auto &thread : readers) thread.join(); check(!failed);
    if (writer_error) std::rethrow_exception(writer_error);
    phase = "bounded read and lifecycle lock";
    bool rejected = false; try { read(status, 16); } catch (...) { rejected = true; } check(rejected);
    stop(root); check(fs::exists(root / "stop"));
    { Handle lock(CreateFileW((root / "host.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr)); check(active(root)); }
    check(!active(root));
    phase = "status demand";
    check(!status_observed(root));
    request_status(root); check(status_observed(root));
    fs::last_write_time(root / "status-demand", fs::file_time_type::clock::now() - std::chrono::seconds(6));
    check(!status_observed(root));
    request_status(root); check(status_observed(root));
    fs::last_write_time(root / "status-demand", fs::file_time_type::clock::now() + std::chrono::seconds(6));
    check(!status_observed(root));
    phase = "ID module compatibility";
    check(!module_supports_id(root));
    for (const auto version : {"0.1.2", "invalid", "0.1.3-extra", "99999999999999999999.0.1"}) {
      write(root / "manifest.json", std::string("{\"module_version\":\"") + version + "\"}");
      check(!module_supports_id(root));
    }
    for (const auto version : {"0.1.3", "0.1.4", "1.0.0"}) {
      write(root / "manifest.json", std::string("{\"module_version\":\"") + version + "\"}");
      check(module_supports_id(root));
    }
    phase = "DHCP convergence";
    check(adapter_ipv4(R"([{"ipv4":"10.200.122.2","cost":"Local"},{"ipv4":"10.200.122.1"}])", "10.200.122.0") == "10.200.122.2");
    check(adapter_ipv4(R"([{"ipv4":"10.126.126.1","cost":"Local"},{"ipv4":"10.200.122.1"}])", "10.200.122.0").empty());
    check(adapter_ipv4(R"([{"ipv4":null,"cost":"Local"},{"ipv4":"10.200.122.1"}])", "10.200.122.0").empty());
    check(adapter_ipv4(R"([{"ipv4":"10.200.122.1","cost":"p2p"},{"ipv4":"10.200.122.2","cost":"Local"}])", "10.200.122.0").empty());
    for (const auto address : {"10.200.122.0", "10.200.122.255", "10.200.123.2", "10.200.122.256", "10.200.122.2.9", "127.0.0.1"})
      check(adapter_ipv4(std::string("[{\"cost\":\"Local\",\"ipv4\":\"") + address + "\"}]", "10.200.122.0").empty());
    phase = "command line quoting";
    const auto input = L"C:\\path with spaces\\quoted\"\\";
    int count = 0; auto parsed = CommandLineToArgvW((L"program " + quote(input)).c_str(), &count);
    check(parsed && count == 2 && std::wstring(parsed[1]) == input); LocalFree(parsed);
    phase = "Beam ID derivation";
    // Reference values from Python hashlib; Android and other clients must derive the same network.
    Profile shared; shared.id = "482913557"; shared.peers = "tcp://node.example:11010";
    derive_identity(shared); validate(shared);
    check(shared.network == "beam-d371c47eae48888ff9c0d7c0ba6bab5a");
    check(shared.secret == "468df3c90119d28c62f430c85d4862ebad9e322eab3dada762841ad0ea2d60f3");
    check(shared.subnet == "10.200.122.0" && address(shared) == "10.200.122.1:49000");
    Profile other; other.id = "482913558"; derive_identity(other);
    check(other.network != shared.network && other.secret != shared.secret);
    bool invalid = false; try { Profile bad; bad.id = "12345"; derive_identity(bad); } catch (...) { invalid = true; } check(invalid);
    for (int i = 0; i < 2000; ++i) {
      const auto id = random_id();
      check(id.size() == 9 && id[0] != '0' && id.find_first_not_of("0123456789") == std::string::npos);
    }
    phase = "Windows Job containment";
    wchar_t self[MAX_PATH]; check(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    Handle child;
    {
      Handle job(CreateJobObjectW(nullptr, nullptr));
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      check(SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits));
      child.value = spawn(fs::path(self), L"--child", job.value);
      // CreateProcess without a priority flag follows Windows defaults: children
      // inherit IDLE/BELOW_NORMAL parents, otherwise use NORMAL. Hosted CI may
      // itself run at BELOW_NORMAL; that must not be mistaken for an explicit
      // helper downgrade. Production spawn() intentionally uses the OS default.
      const DWORD parent_priority = GetPriorityClass(GetCurrentProcess());
      check(parent_priority != 0);
      const DWORD expected_priority = parent_priority == IDLE_PRIORITY_CLASS || parent_priority == BELOW_NORMAL_PRIORITY_CLASS
        ? parent_priority : NORMAL_PRIORITY_CLASS;
      check(GetPriorityClass(child.value) == expected_priority);
      Handle background(spawn(fs::path(self), L"--child", job.value, nullptr, BELOW_NORMAL_PRIORITY_CLASS));
      check(GetPriorityClass(background.value) == BELOW_NORMAL_PRIORITY_CLASS);
      check(WaitForSingleObject(child.value, 100) == WAIT_TIMEOUT);
    }
    check(WaitForSingleObject(child.value, 3000) == WAIT_OBJECT_0);
    std::cout << "Concurrent atomic state reads, bounded files, lifecycle lock, stop marker, quoting and Windows Job cleanup passed\n";
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << phase << ": " << error.what() << std::endl;
    // Remove only the freshly created, checked child of the Windows temp directory.
    check(fs::equivalent(root.parent_path(), fs::path(temporary))); fs::remove_all(root); return 1;
  }
  check(fs::equivalent(root.parent_path(), fs::path(temporary))); fs::remove_all(root);
  return 0;
}

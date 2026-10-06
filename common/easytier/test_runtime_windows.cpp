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
    phase = "command line quoting";
    const auto input = L"C:\\path with spaces\\quoted\"\\";
    int count = 0; auto parsed = CommandLineToArgvW((L"program " + quote(input)).c_str(), &count);
    check(parsed && count == 2 && std::wstring(parsed[1]) == input); LocalFree(parsed);
    phase = "Windows Job containment";
    wchar_t self[MAX_PATH]; check(GetModuleFileNameW(nullptr, self, MAX_PATH) != 0);
    Handle child;
    {
      Handle job(CreateJobObjectW(nullptr, nullptr));
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      check(SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits));
      child.value = spawn(fs::path(self), L"--child", job.value);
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

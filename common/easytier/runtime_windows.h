#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <aclapi.h>
#include <iphlpapi.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>
#include "profile.h"

namespace beam::easytier {
namespace fs = std::filesystem;
struct Handle {
  HANDLE value = nullptr;
  explicit Handle(HANDLE h = nullptr): value(h) {}
  ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;
};
inline std::string read(const fs::path &file, size_t limit = 1024 * 1024) {
  Handle stream(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (stream.value == INVALID_HANDLE_VALUE) {
    if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) return {};
    throw std::runtime_error("Cannot read EasyTier state");
  }
  std::string text;
  char buffer[4096];
  DWORD count = 0;
  for (;;) {
    if (!ReadFile(stream.value, buffer, sizeof buffer, &count, nullptr))
      throw std::runtime_error("Cannot read EasyTier state");
    if (!count) break;
    text.append(buffer, count);
    if (text.size() > limit) throw std::runtime_error("File too large");
  }
  return text;
}
// Remove inherited permissions for the network secret; preserve owner + SYSTEM + administrators.
inline void private_directory(const fs::path &directory) {
  fs::create_directories(directory);
  PSID owner = nullptr;
  PSECURITY_DESCRIPTOR owner_sd = nullptr;
  if (GetNamedSecurityInfoW(directory.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                           &owner, nullptr, nullptr, nullptr, &owner_sd) != ERROR_SUCCESS)
    throw std::runtime_error("Cannot read credential directory owner");
  LPWSTR sid = nullptr;
  if (!ConvertSidToStringSidW(owner, &sid)) { LocalFree(owner_sd); throw std::runtime_error("Cannot read owner SID"); }
  const auto permissions = L"D:P(A;OICI;FA;;;" + std::wstring(sid) + L")(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
  LocalFree(sid); LocalFree(owner_sd);
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        permissions.c_str(), SDDL_REVISION_1, &sd, nullptr))
    throw std::runtime_error("Cannot protect network credentials");
  bool okay = SetFileSecurityW(directory.c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, sd);
  LocalFree(sd);
  if (!okay) throw std::runtime_error("Cannot protect network credentials");
}
inline void write(const fs::path &file, const std::string &text) {
  const auto temporary = fs::path(file.wstring() + L".tmp");
  { std::ofstream stream(temporary, std::ios::binary | std::ios::trunc); stream << text;
    if (!stream) throw std::runtime_error("Cannot save EasyTier state"); }
  // Windows 10 POSIX replacement keeps an already open reader on its old,
  // complete snapshot. ReplaceFileW briefly removes the target name.
  Handle source(CreateFileW(temporary.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (source.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open EasyTier state replacement");
  const auto name = fs::absolute(file).wstring();
  struct RenameInfo { DWORD flags; HANDLE root; DWORD length; wchar_t name[1]; };
  static_assert(offsetof(RenameInfo, name) == offsetof(FILE_RENAME_INFO, FileName));
  std::vector<unsigned char> storage(offsetof(RenameInfo, name) + (name.size() + 1) * sizeof(wchar_t));
  auto info = reinterpret_cast<RenameInfo *>(storage.data());
  info->flags = 0x1 | 0x2; // FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS
  info->root = nullptr; info->length = static_cast<DWORD>(name.size() * sizeof(wchar_t));
  memcpy(info->name, name.c_str(), (name.size() + 1) * sizeof(wchar_t));
  for (int attempt = 0; attempt < 10; ++attempt) {
    if (SetFileInformationByHandle(source.value, FileRenameInfoEx,
                                  info, static_cast<DWORD>(storage.size()))) return;
    const auto error = GetLastError();
    if (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) break;
    Sleep(20);
  }
  throw std::runtime_error("Cannot replace EasyTier state: " + std::to_string(GetLastError()));
}
inline fs::path executable_directory() {
  std::vector<wchar_t> path(32768);
  DWORD count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (!count || count >= path.size()) throw std::runtime_error("Cannot locate Beam module");
  return fs::path(std::wstring(path.data(), count)).parent_path();
}
inline std::string random_hex(size_t bytes) {
  std::vector<unsigned char> buffer(bytes);
  if (BCryptGenRandom(nullptr, buffer.data(), static_cast<ULONG>(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG))
    throw std::runtime_error("Cannot create secure network invitation");
  std::ostringstream text;
  for (auto b : buffer) text << std::hex << std::setw(2) << std::setfill('0') << unsigned(b);
  return text.str();
}
inline std::string sha256(const fs::path &file) {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) return {};
  if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0)) { BCryptCloseAlgorithmProvider(algorithm, 0); return {}; }
  std::ifstream input(file, std::ios::binary);
  bool okay = bool(input);
  unsigned char buffer[65536], result[32];
  while (input.read(reinterpret_cast<char *>(buffer), sizeof buffer) || input.gcount())
    okay = okay && !BCryptHashData(hash, buffer, static_cast<ULONG>(input.gcount()), 0);
  okay = okay && !BCryptFinishHash(hash, result, sizeof result, 0);
  BCryptDestroyHash(hash); BCryptCloseAlgorithmProvider(algorithm, 0);
  if (!okay) return {};
  std::ostringstream text;
  for (auto b : result) text << std::hex << std::setw(2) << std::setfill('0') << unsigned(b);
  return text.str();
}
inline bool module_verified(const fs::path &module) {
  return sha256(module / "easytier-core.exe") == "3c4a4469bfc87f5d39a4c478b80a7494b9252920960f97f9d6324d5ab788ea8e" &&
    sha256(module / "easytier-cli.exe") == "d19fa78340b30a67d500d6ddee50ceb251fa8412964242ac3de0420e730d6fa9" &&
    sha256(module / "wintun.dll") == "e5da8447dc2c320edc0fc52fa01885c103de8c118481f683643cacc3220dafce" &&
    sha256(module / "WinDivert64.sys") == "8da085332782708d8767bcace5327a6ec7283c17cfb85e40b03cd2323a90ddc2";
}
inline std::wstring quote(const std::wstring &text) {
  // CommandLineToArgvW quoting, including paths ending in a backslash.
  std::wstring result = L"\"";
  size_t slashes = 0;
  for (wchar_t ch : text) {
    if (ch == L'\\') { ++slashes; continue; }
    result.append(slashes * (ch == L'\"' ? 2 : 1), L'\\'); slashes = 0;
    if (ch == L'\"') result += L'\\';
    result += ch;
  }
  result.append(slashes * 2, L'\\'); return result + L'\"';
}
inline HANDLE spawn(const fs::path &exe, const std::wstring &arguments, HANDLE job, HANDLE output = nullptr) {
  SECURITY_ATTRIBUTES attributes {sizeof(attributes), nullptr, TRUE};
  Handle null_file(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &attributes, OPEN_EXISTING, 0, nullptr));
  STARTUPINFOW startup {}; startup.cb = sizeof startup;
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = null_file.value; startup.hStdOutput = output ? output : null_file.value; startup.hStdError = null_file.value;
  std::wstring command = quote(exe.wstring()) + L" " + arguments;
  PROCESS_INFORMATION process {};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                      nullptr, exe.parent_path().c_str(), &startup, &process))
    throw std::runtime_error("Cannot start EasyTier process");
  Handle thread(process.hThread);
  if (!AssignProcessToJobObject(job, process.hProcess)) {
    TerminateProcess(process.hProcess, 1); CloseHandle(process.hProcess);
    throw std::runtime_error("Cannot contain EasyTier process");
  }
  ResumeThread(thread.value); return process.hProcess;
}
inline bool active(const fs::path &directory) {
  Handle lock(CreateFileW((directory / "host.lock").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
  return lock.value == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
}
inline void stop(const fs::path &directory) {
  if (fs::is_directory(directory)) write(directory / "stop", "stop\n");
}
inline bool adapter_ready(const std::string &peers_json) {
  std::smatch match;
  if (!std::regex_search(peers_json, match, std::regex(R"re("ipv4"\s*:\s*"([0-9.]+)")re"))) return false;
  unsigned b[4] {};
  if (sscanf(match[1].str().c_str(), "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]) != 4) return false;
  const DWORD expected = b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24);
  ULONG size = 0; GetIpAddrTable(nullptr, &size, FALSE);
  if (!size) return false;
  std::vector<unsigned char> buffer(size);
  auto table = reinterpret_cast<MIB_IPADDRTABLE *>(buffer.data());
  if (GetIpAddrTable(table, &size, FALSE) != NO_ERROR) return false;
  for (DWORD i = 0; i < table->dwNumEntries; ++i) {
    if (table->table[i].dwAddr != expected) continue;
    MIB_IFROW row {}; row.dwIndex = table->table[i].dwIndex;
    if (GetIfEntry(&row) == NO_ERROR && row.dwOperStatus == MIB_IF_OPER_STATUS_OPERATIONAL) return true;
  }
  return false;
}
inline void launch(const fs::path &module, const fs::path &directory, bool elevate) {
  if (active(directory)) throw std::runtime_error("EasyTier is already running");
  if (!fs::is_regular_file(module / "beam-easytier-host.exe") || !module_verified(module))
    throw std::runtime_error("Install the verified Beam EasyTier module first");
  private_directory(directory);
  std::error_code ignored; fs::remove(directory / "stop", ignored);
  fs::remove(directory / "status.json", ignored);
  const auto arguments = quote((directory / "profile").wstring()) + L" " + std::to_wstring(GetCurrentProcessId());
  SHELLEXECUTEINFOW shell {}; shell.cbSize = sizeof shell; shell.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
  const auto executable = (module / "beam-easytier-host.exe").wstring();
  shell.lpVerb = elevate ? L"runas" : L"open"; shell.lpFile = executable.c_str();
  shell.lpParameters = arguments.c_str(); shell.nShow = SW_HIDE;
  if (!ShellExecuteExW(&shell)) throw std::runtime_error("EasyTier launch was cancelled or failed");
  Handle process(shell.hProcess);
  // Wait for the helper's lock before re-enabling Start in either interface.
  for (int i = 0; i < 50; ++i) {
    if (active(directory)) return;
    if (process.value && WaitForSingleObject(process.value, 100) == WAIT_OBJECT_0) break;
    if (!process.value) Sleep(100);
  }
  throw std::runtime_error("EasyTier helper did not start");
}
}
#endif

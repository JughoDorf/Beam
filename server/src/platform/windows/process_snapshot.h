/**
 * @file Process list of one Windows session in a single system call.
 *
 * NtQuerySystemInformation(SystemProcessInformation) returns the image name, parent, session and
 * creation time together, so no process has to be opened (Toolhelp plus OpenProcess cost ~3x more).
 * The entry prefix is the long-stable layout behind winternl.h's SYSTEM_PROCESS_INFORMATION; the
 * native test checks it against the Windows SDK.
 */
#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "src/beam/audio_exclusion.h"

namespace beam::process_snapshot {
  /** Leading fields of SYSTEM_PROCESS_INFORMATION; thread records that follow are not read. */
  struct entry {
    ULONG next_offset;
    ULONG threads;
    LARGE_INTEGER working_set_private;
    ULONG hard_faults;
    ULONG threads_high_watermark;
    ULONGLONG cycle_time;
    LARGE_INTEGER create_time;
    LARGE_INTEGER user_time;
    LARGE_INTEGER kernel_time;
    USHORT name_length;  ///< UNICODE_STRING Length, in bytes.
    USHORT name_capacity;
    PWSTR name;
    LONG base_priority;
    HANDLE process_id;
    HANDLE parent_id;
    ULONG handle_count;
    ULONG session_id;
  };

  inline std::string utf8(const wchar_t *text, int chars) {
    if (!text || chars <= 0) return {};
    const auto size = WideCharToMultiByte(CP_UTF8, 0, text, chars, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, chars, result.data(), size, nullptr, nullptr);
    return result;
  }

  /** Reusable buffer; one instance per polling thread. */
  class reader {
  public:
    /** Processes of @p session (the caller's session by default); nullopt if the system call fails. */
    std::optional<std::vector<audio_exclusion::process>> read(std::optional<DWORD> session = std::nullopt) {
      DWORD wanted = 0;
      if (session) wanted = *session;
      else if (!ProcessIdToSessionId(GetCurrentProcessId(), &wanted)) return std::nullopt;
      using query_fn = LONG(WINAPI *)(int, PVOID, ULONG, PULONG);
      static const auto query = reinterpret_cast<query_fn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
      if (!query) return std::nullopt;
      constexpr int system_process_information = 5;
      constexpr LONG info_length_mismatch = static_cast<LONG>(0xC0000004);
      for (int attempt = 0;; ++attempt) {
        ULONG size = 0;
        const auto status = query(system_process_information, buffer.data(), static_cast<ULONG>(buffer.size()), &size);
        if (status >= 0) break;
        if (status != info_length_mismatch || attempt >= 4) return std::nullopt;
        // Processes may start between calls; leave headroom instead of retrying on every poll.
        buffer.resize((std::max)(static_cast<size_t>(size) + 64 * 1024, buffer.size() * 2));
      }
      std::vector<audio_exclusion::process> result;
      result.reserve(256);
      for (size_t offset = 0; offset + sizeof(entry) <= buffer.size();) {
        const auto *p = reinterpret_cast<const entry *>(buffer.data() + offset);
        if (p->session_id == wanted && p->process_id) {
          result.push_back({static_cast<std::uint32_t>(reinterpret_cast<ULONG_PTR>(p->process_id)),
                            static_cast<std::uint32_t>(reinterpret_cast<ULONG_PTR>(p->parent_id)),
                            static_cast<std::uint64_t>(p->create_time.QuadPart), utf8(p->name, p->name_length / 2)});
        }
        if (!p->next_offset) break;
        offset += p->next_offset;
      }
      return result;
    }

  private:
    std::vector<unsigned char> buffer = std::vector<unsigned char>(512 * 1024);
  };
}

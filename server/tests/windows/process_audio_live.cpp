// Native audio-only fixture. Own quiet test tones; no PCM recording, device changes or Beam service.
// Extra modes used by the loopback stream check (client/tests/perf/audio_exclusion_check.py):
//   tone <Hz> <parent pid> [seconds] [burst ms]   quiet tone (or one short burst) while the parent lives
//   idle <parent pid> [seconds]                   no audio session at all
//   measure <pid> <seconds> <Hz>...               levels of what one process tree plays, as JSON numbers
#include "src/platform/windows/process_loopback.h"
#include "src/platform/windows/process_snapshot.h"
#include <audioclientactivationparams.h>
#include <winternl.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include <stdexcept>

using namespace beam::process_loopback;
#ifndef BEAM_RUST_HOST
static_assert(sizeof(activation_params) == sizeof(AUDIOCLIENT_ACTIVATION_PARAMS));
static_assert(offsetof(activation_params, pid) == offsetof(AUDIOCLIENT_ACTIVATION_PARAMS, ProcessLoopbackParams));
#endif
static_assert(AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK == 1 && PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE == 1);
// The process snapshot reads the documented members of winternl.h's SYSTEM_PROCESS_INFORMATION.
using beam::process_snapshot::entry;
static_assert(offsetof(entry, threads) == offsetof(SYSTEM_PROCESS_INFORMATION, NumberOfThreads));
static_assert(offsetof(entry, name_length) == offsetof(SYSTEM_PROCESS_INFORMATION, ImageName));
static_assert(offsetof(entry, name) == offsetof(SYSTEM_PROCESS_INFORMATION, ImageName) + offsetof(UNICODE_STRING, Buffer));
static_assert(offsetof(entry, process_id) == offsetof(SYSTEM_PROCESS_INFORMATION, UniqueProcessId));
static_assert(offsetof(entry, parent_id) == offsetof(SYSTEM_PROCESS_INFORMATION, Reserved2));
static_assert(offsetof(entry, session_id) == offsetof(SYSTEM_PROCESS_INFORMATION, SessionId));
static_assert(offsetof(entry, create_time) == offsetof(SYSTEM_PROCESS_INFORMATION, Reserved1) + 24);

void require(bool ok, const char *message) { if (!ok) throw std::runtime_error(message); }

struct child {
  PROCESS_INFORMATION info {};
  child(const std::wstring &command) {
    STARTUPINFOW startup {};
    startup.cb = sizeof(startup);
    auto writable = command;
    require(CreateProcessW(nullptr, writable.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
      nullptr, nullptr, &startup, &info), "create owned tone process");
  }
  ~child() {
    // Each fixture child monitors its parent's lifetime and exits, including grandchildren.
    if (info.hProcess) { TerminateProcess(info.hProcess, 0); WaitForSingleObject(info.hProcess, 2000); CloseHandle(info.hProcess); }
    if (info.hThread) CloseHandle(info.hThread);
  }
};

std::wstring executable() { wchar_t path[32768]; GetModuleFileNameW(nullptr, path, 32768); return L"\"" + std::wstring(path) + L"\""; }

void tone(double frequency, DWORD parent_pid, int seconds = 18, int burst_ms = 0) {
  require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "tone COM");
  ComPtr<IMMDeviceEnumerator> devices;
  ComPtr<IMMDevice> endpoint;
  ComPtr<IAudioClient> client;
  ComPtr<IAudioRenderClient> render;
  require(SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))), "enumerator");
  require(SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint)), "default speaker");
  require(SUCCEEDED(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(client.GetAddressOf()))), "tone client");
  WAVEFORMATEX f {};
  f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT; f.nChannels = 2; f.nSamplesPerSec = 48000;
  f.wBitsPerSample = 32; f.nBlockAlign = 8; f.nAvgBytesPerSec = 384000;
  require(SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
    AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 0, 0, &f, nullptr)), "tone init");
  require(SUCCEEDED(client->GetService(IID_PPV_ARGS(&render))), "tone renderer");
  UINT32 capacity = 0; client->GetBufferSize(&capacity);
  require(SUCCEEDED(client->Start()), "tone start");
  const auto parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
  require(parent != nullptr, "owned parent lifetime");
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  const std::uint64_t burst_frames = static_cast<std::uint64_t>(burst_ms) * 48;
  std::uint64_t frame = 0;
  while (std::chrono::steady_clock::now() < until && WaitForSingleObject(parent, 0) == WAIT_TIMEOUT) {
    UINT32 padding = 0; require(SUCCEEDED(client->GetCurrentPadding(&padding)), "tone padding");
    if (capacity > padding) {
      BYTE *data = nullptr;
      const auto count = capacity - padding;
      require(SUCCEEDED(render->GetBuffer(count, &data)), "tone buffer");
      auto *samples = reinterpret_cast<float *>(data);
      for (unsigned i = 0; i < count; ++i, ++frame)
        samples[2*i] = samples[2*i+1] = burst_frames && frame >= burst_frames ? 0.0f :
          static_cast<float>(0.008 * std::sin(2 * 3.141592653589793 * frequency * frame / 48000));
      require(SUCCEEDED(render->ReleaseBuffer(count, 0)), "tone release");
    }
    Sleep(3);
  }
  client->Stop(); CloseHandle(parent);
  render.Reset(); client.Reset(); endpoint.Reset(); devices.Reset(); CoUninitialize();
}

// The single-call snapshot must agree with Toolhelp and GetProcessTimes, and be cheap enough to poll.
void check_snapshot(const PROCESS_INFORMATION &root) {
  beam::process_snapshot::reader reader;
  const auto list = reader.read();
  require(list && list->size() > 5, "process snapshot");
  auto find = [&](DWORD id) {
    const auto it = std::find_if(list->begin(), list->end(), [&](const auto &p) { return p.id == id; });
    require(it != list->end(), "own process in snapshot");
    return *it;
  };
  for (const auto id : {GetCurrentProcessId(), root.dwProcessId}) {
    const auto p = find(id);
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    FILETIME created {}, exited {}, kernel {}, user {};
    require(handle && GetProcessTimes(handle, &created, &exited, &kernel, &user), "process times");
    CloseHandle(handle);
    require(p.created == ((std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime), "creation time matches");
    require(p.executable == "process-audio-live.exe", "image name matches");
  }
  require(find(root.dwProcessId).parent == GetCurrentProcessId(), "parent matches");
  // Same IDs, parents and names as Toolhelp for this session (processes may come and go in between).
  DWORD session = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &session);
  const auto tool = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  PROCESSENTRY32W e {};
  e.dwSize = sizeof(e);
  size_t same = 0, compared = 0;
  if (Process32FirstW(tool, &e)) do {
    DWORD s = 0;
    if (!ProcessIdToSessionId(e.th32ProcessID, &s) || s != session) continue;
    ++compared;
    const auto it = std::find_if(list->begin(), list->end(), [&](const auto &p) { return p.id == e.th32ProcessID; });
    if (it != list->end() && it->parent == e.th32ParentProcessID &&
        it->executable == beam::process_snapshot::utf8(e.szExeFile, static_cast<int>(wcslen(e.szExeFile)))) ++same;
  } while (Process32NextW(tool, &e));
  CloseHandle(tool);
  require(compared > 5 && same + 2 >= compared, "snapshot agrees with Toolhelp");
  std::vector<double> ms;
  for (int i = 0; i < 100; ++i) {
    const auto t = std::chrono::steady_clock::now();
    require(reader.read().has_value(), "repeat snapshot");
    ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
  }
  std::sort(ms.begin(), ms.end());
  std::printf("snapshot: %zu processes in session, %zu/%zu match Toolhelp, median %.2f ms, p95 %.2f ms\n",
              list->size(), same, compared, ms[50], ms[95]);
}

// Levels of one process tree's playback in 50 ms blocks; only these numbers leave the process.
int measure_tree(DWORD pid, int seconds, const std::vector<double> &frequencies) {
  capture input;
  const auto hr = input.start(pid, 2, 48000, false);
  if (FAILED(hr)) { std::printf("{\"error\": %ld}\n", hr); return 2; }
  std::vector<float> out(480 * 2);
  const size_t block = 2400;  // 50 ms
  std::vector<std::vector<double>> blocks;
  std::vector<double> real(frequencies.size()), imag(frequencies.size());
  std::uint64_t frame = 0, in_block = 0;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < until) {
    const auto status = input.sample(out);
    if (FAILED(status)) { std::printf("{\"error\": %ld}\n", status); return 2; }
    if (status != S_OK) continue;
    for (size_t i = 0; i < out.size(); i += 2, ++frame) {
      for (size_t j = 0; j < frequencies.size(); ++j) {
        const auto phase = 2 * 3.141592653589793 * frequencies[j] * frame / 48000;
        real[j] += out[i] * std::cos(phase); imag[j] += out[i] * std::sin(phase);
      }
      if (++in_block == block) {
        std::vector<double> powers;
        for (size_t j = 0; j < frequencies.size(); ++j) {
          powers.push_back(std::hypot(real[j], imag[j]) / block);
          real[j] = imag[j] = 0;
        }
        blocks.push_back(powers);
        in_block = 0;
      }
    }
  }
  std::printf("{\"frames\": %llu, \"blocks\": [", static_cast<unsigned long long>(frame));
  for (size_t b = 0; b < blocks.size(); ++b) {
    std::printf("%s[", b ? ", " : "");
    for (size_t j = 0; j < blocks[b].size(); ++j) std::printf("%s%.8f", j ? ", " : "", blocks[b][j]);
    std::printf("]");
  }
  std::printf("]}\n");
  return 0;
}

std::vector<double> measure(capture &input) {
  std::vector<float> out(480 * 2);
  double real[3] {}, imag[3] {};
  const double frequencies[] {440, 880, 1320};
  std::uint64_t frame = 0;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < until) {
    const auto hr = input.sample(out);
    require(SUCCEEDED(hr), "sample native loopback");
    if (hr != S_OK) continue;
    for (size_t i = 0; i < out.size(); i += 2, ++frame) for (int j = 0; j < 3; ++j) {
      const auto phase = 2 * 3.141592653589793 * frequencies[j] * frame / 48000;
      real[j] += out[i] * std::cos(phase); imag[j] += out[i] * std::sin(phase);
    }
  }
  require(frame > 48000, "continuous captured frames");
  std::vector<double> powers;
  for (int j = 0; j < 3; ++j) powers.push_back(std::hypot(real[j], imag[j]) / frame);
  return powers;
}

int main(int argc, char **argv) {
  try {
    if (argc >= 4 && argc <= 6 && std::string(argv[1]) == "tone") {
      tone(std::stod(argv[2]), static_cast<DWORD>(std::stoul(argv[3])), argc > 4 ? std::stoi(argv[4]) : 18,
           argc > 5 ? std::stoi(argv[5]) : 0);
      return 0;
    }
    if ((argc == 3 || argc == 4) && std::string(argv[1]) == "idle") {
      const auto parent = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(std::stoul(argv[2])));
      require(parent != nullptr, "owned parent lifetime");
      WaitForSingleObject(parent, argc == 4 ? std::stoul(argv[3]) * 1000 : 60000);
      CloseHandle(parent);
      return 0;
    }
    if (argc >= 5 && std::string(argv[1]) == "measure") {
      std::vector<double> frequencies;
      for (int i = 4; i < argc; ++i) frequencies.push_back(std::stod(argv[i]));
      return measure_tree(static_cast<DWORD>(std::stoul(argv[2])), std::stoi(argv[3]), frequencies);
    }
    if (argc == 3 && std::string(argv[1]) == "root") {
      child nested(executable() + L" tone 1320 " + std::to_wstring(GetCurrentProcessId()));
      tone(880, static_cast<DWORD>(std::stoul(argv[2]))); return 0;
    }
    require(supported(), "process loopback supported by this Windows");
    child excluded(executable() + L" root " + std::to_wstring(GetCurrentProcessId()));
    child included(executable() + L" tone 440 " + std::to_wstring(GetCurrentProcessId()));
    Sleep(600);
    check_snapshot(excluded.info);
    capture input;
    require(SUCCEEDED(input.start(excluded.info.dwProcessId, 2, 48000, false)), "include tree activation");
    const auto before = measure(input);
    input.stop();
    require(SUCCEEDED(input.start(excluded.info.dwProcessId, 2)), "exclude tree activation");
    const auto after = measure(input);
    std::printf("include: %.8f %.8f %.8f\nexclude: %.8f %.8f %.8f\n", before[0],before[1],before[2],after[0],after[1],after[2]);
    require(before[1] > 0.0001 && before[2] > 0.0001, "root and child signals included");
    require(after[0] > 0.0001, "other application still audible");
    require(after[1] < before[1]*0.03 && after[2] < before[2]*0.03, "root AND child signals excluded");
    input.stop();
#ifdef BEAM_RUST_HOST
    {
      child retiring(executable() + L" idle " + std::to_wstring(GetCurrentProcessId()));
      require(SUCCEEDED(input.start(retiring.info.dwProcessId, 2)), "retiring process activates");
      require(TerminateProcess(retiring.info.hProcess, 0), "terminate owned idle process");
      require(WaitForSingleObject(retiring.info.hProcess, 2000) == WAIT_OBJECT_0, "idle process exited");
      std::vector<float> out(480 * 2);
      require(input.sample(out) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND), "ended process cannot return audio");
      input.stop();
    }
#endif
    DWORD handles_before = 0, handles_after = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles_before);
    std::vector<unsigned> activation;
    for (int cycle = 0; cycle < 12; ++cycle) {
      require(SUCCEEDED(input.start(excluded.info.dwProcessId, cycle % 3 == 0 ? 2 : cycle % 3 == 1 ? 6 : 8)), "stereo/surround restart");
      activation.push_back(input.activation_ms());
      input.stop();
    }
    // Failed starts (wrong identity, missing process) must release everything they opened.
    for (int cycle = 0; cycle < 50; ++cycle) {
      require(input.start(excluded.info.dwProcessId, 2, 48000, true, 1) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND), "reused PID refused");
      require(FAILED(input.start(0xFFFFFFF0u, 2)), "missing process refused");
    }
    Sleep(100);
    GetProcessHandleCount(GetCurrentProcess(), &handles_after);
    std::printf("handles: before %lu after %lu\n", handles_before, handles_after);
    require(handles_after <= handles_before+3, "bounded native handles after restarts and failed starts");
    require(input.start(0, 2) == E_INVALIDARG && input.start(excluded.info.dwProcessId, 3) == E_INVALIDARG, "bad formats rejected");
    std::sort(activation.begin(), activation.end());
    std::printf("activation: median %u ms, max %u ms over %zu starts\n", activation[activation.size() / 2], activation.back(), activation.size());
    require(activation.back() < 1000, "activation completes well within the 5 s bound");
    std::puts("PROCESS AUDIO LIVE PASS: other audio preserved, process AND child excluded, 2/6/8 channels, bounded lifecycle");
    return 0;
  } catch (const std::exception &e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}

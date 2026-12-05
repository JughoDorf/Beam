/** @file Native WASAPI process-tree capture, isolated from the original endpoint backend. */
#pragma once
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <objidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <memory>
#include <vector>
#include "src/beam/process_audio_version.h"

#ifdef BEAM_RUST_HOST
extern "C" {
  void *beam_process_audio_start(std::uint32_t, std::uint32_t, std::uint32_t, bool, std::uint64_t, std::uint32_t *, HRESULT *);
  HRESULT beam_process_audio_sample(void *, float *, std::size_t);
  void beam_process_audio_close(void *);
}
#endif

namespace beam::process_loopback {
  using Microsoft::WRL::ComPtr;

  inline bool supported() {
    using version_fn = LONG (WINAPI *)(OSVERSIONINFOW *);
    const auto fn = reinterpret_cast<version_fn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW version {};
    version.dwOSVersionInfoSize = sizeof(version);
    return fn && fn(&version) == 0 && process_audio_version::eligible(version.dwMajorVersion, version.dwBuildNumber);
  }

#ifdef BEAM_RUST_HOST
  class capture {
  public:
    HRESULT start(DWORD pid, unsigned channels, unsigned rate = 48000, bool exclude = true, std::uint64_t expected_created = 0) {
      stop();
      if (!supported()) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
      HRESULT status = E_FAIL;
      backend.reset(beam_process_audio_start(pid, channels, rate, exclude, expected_created, &last_activation_ms, &status));
      return status;
    }

    void stop() { backend.reset(); }

    HRESULT sample(std::vector<float> &out) {
      return backend ? beam_process_audio_sample(backend.get(), out.data(), out.size()) : E_UNEXPECTED;
    }

    unsigned activation_ms() const { return last_activation_ms; }

  private:
    std::unique_ptr<void, decltype(&beam_process_audio_close)> backend {nullptr, beam_process_audio_close};
    std::uint32_t last_activation_ms = 0;
  };
#else
  // Documented audioclientactivationparams.h ABI; older MinGW SDKs omit this header.
  struct activation_params {
    int type = 1; // AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK
    DWORD pid = 0;
    int mode = 1; // PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE
  };
  static_assert(sizeof(activation_params) == 12);

  class completion final : public IActivateAudioInterfaceCompletionHandler {
  public:
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT result = E_PENDING;
    ComPtr<IAudioClient> client;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
      if (!out) return E_POINTER;
      *out = nullptr;
      if (iid != IID_IUnknown && iid != __uuidof(IActivateAudioInterfaceCompletionHandler) && iid != IID_IAgileObject)
        return E_NOINTERFACE;
      *out = static_cast<IActivateAudioInterfaceCompletionHandler *>(this);
      AddRef();
      return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
      const auto n = --refs;
      if (!n) delete this;
      return n;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation *operation) override {
      ComPtr<IUnknown> unknown;
      HRESULT activation = E_FAIL;
      result = operation->GetActivateResult(&activation, &unknown);
      if (SUCCEEDED(result)) result = activation;
      if (SUCCEEDED(result)) result = unknown.As(&client);
      SetEvent(ready);
      return S_OK;
    }
  private:
    ~completion() { if (ready) CloseHandle(ready); }
    std::atomic<ULONG> refs {1};
  };

  /** No device formats, volumes or defaults are changed. Waits and buffers are bounded. */
  class capture {
  public:
    capture() = default;
    capture(const capture &) = delete;
    capture &operator=(const capture &) = delete;
    ~capture() {
      stop();
      if (com_initialized) CoUninitialize();
    }

    /** Start capturing; on any failure every handle and COM object of the attempt is released. */
    HRESULT start(DWORD pid, unsigned channels, unsigned rate = 48000, bool exclude = true, std::uint64_t expected_created = 0) {
      stop();
      const auto hr = open(pid, channels, rate, exclude, expected_created);
      if (FAILED(hr)) stop();
      return hr;
    }

    void stop() {
      if (client) client->Stop();
      reader.Reset();
      client.Reset();
      if (event) CloseHandle(event);
      event = nullptr;
      if (process) CloseHandle(process);
      process = nullptr;
      pending.clear();
    }

    /** Milliseconds the last successful activation took (asynchronous activation plus Initialize). */
    unsigned activation_ms() const { return last_activation_ms; }

  private:
    HRESULT open(DWORD pid, unsigned channels, unsigned rate, bool exclude, std::uint64_t expected_created) {
      if (!supported()) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
      const auto began = std::chrono::steady_clock::now();
      if (!com_initialized) {
        const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hr)) return hr;
        com_initialized = true;
      }
      if (!pid || rate != 48000 || (channels != 2 && channels != 6 && channels != 8)) return E_INVALIDARG;
      process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
      if (!process) return HRESULT_FROM_WIN32(GetLastError());
      FILETIME created {}, exited {}, kernel {}, user {};
      if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return HRESULT_FROM_WIN32(GetLastError());
      const auto identity = (std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
      if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT || (expected_created && identity != expected_created))
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
      using activate_fn = HRESULT (WINAPI *)(LPCWSTR, REFIID, PROPVARIANT *, IActivateAudioInterfaceCompletionHandler *, IActivateAudioInterfaceAsyncOperation **);
      // Keep the system DLL loaded for late asynchronous callbacks after an activation timeout.
      static const auto module = LoadLibraryExW(L"Mmdevapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      static const auto activate = module ? reinterpret_cast<activate_fn>(GetProcAddress(module, "ActivateAudioInterfaceAsync")) : nullptr;
      if (!activate) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
      ComPtr<completion> handler;
      handler.Attach(new completion);
      if (!handler->ready) return HRESULT_FROM_WIN32(GetLastError());
      activation_params parameters;
      parameters.pid = pid;
      parameters.mode = exclude ? 1 : 0;
      PROPVARIANT props {};
      props.vt = VT_BLOB;
      props.blob.cbSize = sizeof(parameters);
      props.blob.pBlobData = reinterpret_cast<BYTE *>(&parameters);
      ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
      auto hr = activate(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &props, handler.Get(), &operation);
      if (FAILED(hr)) return hr;
      const auto wait = WaitForSingleObject(handler->ready, 5000);
      if (wait != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError());
      if (FAILED(handler->result)) return handler->result;
      client = handler->client;
      WAVEFORMATEXTENSIBLE format {};
      format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
      format.Format.nChannels = static_cast<WORD>(channels);
      format.Format.nSamplesPerSec = rate;
      format.Format.wBitsPerSample = 32;
      format.Format.nBlockAlign = static_cast<WORD>(channels * sizeof(float));
      format.Format.nAvgBytesPerSec = rate * format.Format.nBlockAlign;
      format.Format.cbSize = sizeof(format) - sizeof(WAVEFORMATEX);
      format.Samples.wValidBitsPerSample = 32;
      format.dwChannelMask = channels == 2 ? 0x3 : channels == 6 ? 0x3F : 0x63F;
      format.SubFormat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
      hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        0, 0, &format.Format, nullptr);
      if (FAILED(hr)) return hr;
      channel_count = channels;
      max_samples = rate / 10 * channels; // At most 100 ms; no unbounded backlog.
      event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (!event) return HRESULT_FROM_WIN32(GetLastError());
      hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void **>(reader.GetAddressOf()));
      if (SUCCEEDED(hr)) hr = client->SetEventHandle(event);
      if (SUCCEEDED(hr)) hr = client->Start();
      if (SUCCEEDED(hr)) last_activation_ms = static_cast<unsigned>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
      return hr;
    }

  public:
    HRESULT sample(std::vector<float> &out) {
      if (!reader || out.empty() || out.size() > max_samples) return E_UNEXPECTED;
      if (pending.size() < out.size()) {
        const auto wait = WaitForSingleObject(event, 40);
        if (wait == WAIT_TIMEOUT) return S_FALSE;
        if (wait != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(GetLastError());
        UINT32 frames = 0;
        auto hr = reader->GetNextPacketSize(&frames);
        unsigned packets = 0;
        while (SUCCEEDED(hr) && frames && packets++ < 64) {
          BYTE *data = nullptr;
          DWORD flags = 0;
          hr = reader->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
          if (FAILED(hr)) return hr;
          const auto count = static_cast<size_t>(frames) * channel_count;
          // Like the original endpoint capture, a discontinuity keeps the samples already received.
          if (pending.size() + count > max_samples) pending.clear();
          const auto keep = (std::min)(count, max_samples);
          const auto old = pending.size();
          pending.resize(old + keep);
          if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::fill(pending.begin() + old, pending.end(), 0.0f);
          else std::memcpy(pending.data() + old, reinterpret_cast<float *>(data) + count - keep, keep * sizeof(float));
          hr = reader->ReleaseBuffer(frames);
          if (FAILED(hr)) return hr;
          hr = reader->GetNextPacketSize(&frames);
        }
        if (FAILED(hr)) return hr;
      }
      if (pending.size() < out.size()) return S_FALSE;
      std::copy_n(pending.begin(), out.size(), out.begin());
      pending.erase(pending.begin(), pending.begin() + out.size());
      return S_OK;
    }
  private:
    unsigned last_activation_ms = 0;
    bool com_initialized = false;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> reader;
    HANDLE event = nullptr;
    HANDLE process = nullptr;
    unsigned channel_count = 0;
    size_t max_samples = 0;
    std::vector<float> pending;
  };
#endif
}

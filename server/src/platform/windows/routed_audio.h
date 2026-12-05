/** @file Read-only WASAPI routing inspection, also available on Windows 10. */
#pragma once
#include "src/beam/audio_route.h"
#ifdef BEAM_RUST_HOST
#include "audio_apps_rust.h"
#else
#include "process_loopback.h"
#include "process_snapshot.h"
#include <audiopolicy.h>
#include <propsys.h>
#endif

namespace beam::routed_audio {
  struct device { std::string id, name; bool is_default; };

#ifdef BEAM_RUST_HOST
  inline std::vector<device> devices() {
    std::vector<device> result;
    beam_audio_list_devices([](void *context, const char *id, std::size_t id_size,
        const char *name, std::size_t name_size, bool is_default) noexcept {
      auto &devices = *static_cast<std::vector<device> *>(context);
      devices.push_back({std::string(id, id_size), std::string(name, name_size), is_default});
    }, &result);
    return result;
  }

  inline audio_route::status inspect(const std::string &app, const std::string &capture_id) {
    return static_cast<audio_route::status>(beam_audio_route_inspect(audio_text(app), audio_text(capture_id)));
  }
#else
  using Microsoft::WRL::ComPtr;

  class com_scope {
  public:
    com_scope() : result(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~com_scope() { if (SUCCEEDED(result)) CoUninitialize(); }
  private:
    HRESULT result;
  };

  inline std::string id(IMMDevice *device) {
    LPWSTR value = nullptr;
    if (!device || FAILED(device->GetId(&value))) return {};
    const auto result = process_snapshot::utf8(value, static_cast<int>(wcslen(value)));
    CoTaskMemFree(value);
    return result;
  }

  inline std::vector<device> devices() {
    com_scope com;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDeviceCollection> endpoints;
    ComPtr<IMMDevice> current;
    UINT count = 0;
    std::vector<device> result;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &endpoints)) ||
        FAILED(endpoints->GetCount(&count))) return result;
    enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &current);
    const auto current_id = id(current.Get());
    constexpr PROPERTYKEY friendly_name {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
    for (UINT i = 0; i < count; ++i) {
      ComPtr<IMMDevice> endpoint;
      ComPtr<IPropertyStore> properties;
      if (FAILED(endpoints->Item(i, &endpoint))) continue;
      auto device_id = id(endpoint.Get());
      std::string name = device_id;
      PROPVARIANT value {};
      if (SUCCEEDED(endpoint->OpenPropertyStore(STGM_READ, &properties)) &&
          SUCCEEDED(properties->GetValue(friendly_name, &value)) && value.vt == VT_LPWSTR && value.pwszVal)
        name = process_snapshot::utf8(value.pwszVal, static_cast<int>(wcslen(value.pwszVal)));
      PropVariantClear(&value);
      if (!device_id.empty()) result.push_back({device_id, name, device_id == current_id});
    }
    return result;
  }

  inline audio_route::status inspect(const std::string &app, const std::string &capture_id,
      process_snapshot::reader &reader) {
    using audio_route::status;
    if (!audio_exclusion::valid(app) || app.empty() || !audio_route::valid_device(capture_id)) return status::unavailable;
    com_scope com;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> current;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &current))) return status::unavailable;
    if (id(current.Get()) != capture_id) return status::wrong_device;
    const auto processes = reader.read();
    if (!processes) return status::unavailable;
    ComPtr<IAudioSessionManager2> manager;
    ComPtr<IAudioSessionEnumerator> sessions;
    int count = 0;
    if (FAILED(current->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
        reinterpret_cast<void **>(manager.GetAddressOf()))) ||
        FAILED(manager->GetSessionEnumerator(&sessions)) || FAILED(sessions->GetCount(&count))) return status::unavailable;
    std::vector<std::uint32_t> owners;
    for (int i = 0; i < count; ++i) {
      ComPtr<IAudioSessionControl> control;
      ComPtr<IAudioSessionControl2> session;
      AudioSessionState state = AudioSessionStateExpired;
      DWORD pid = 0;
      if (FAILED(sessions->GetSession(i, &control)) || FAILED(control.As(&session)) ||
          FAILED(session->GetState(&state))) return status::unavailable;
      if (state == AudioSessionStateExpired) continue;
      if (FAILED(session->GetProcessId(&pid))) return status::unavailable;
      if (pid) owners.push_back(pid);
    }
    return audio_route::classify(*processes, app, owners);
  }

  inline audio_route::status inspect(const std::string &app, const std::string &capture_id) {
    process_snapshot::reader reader;
    return inspect(app, capture_id, reader);
  }
#endif
}

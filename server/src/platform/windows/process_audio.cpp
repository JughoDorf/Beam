/** @file Opt-in exclusion of one application's process tree from host audio. */
#include "process_audio.h"
#include "process_loopback.h"
#include "process_snapshot.h"
#include <audiopolicy.h>
#include <avrt.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include "src/beam/audio_exclusion.h"
#include "src/logging.h"
#include "src/platform/common.h"

namespace platf::process_audio {
  namespace {
    using clock = std::chrono::steady_clock;
    using beam::audio_exclusion::choice;

    /** IDs of processes that own an audio session on any active playback device. */
    std::vector<std::uint32_t> audible_processes() {
      std::vector<std::uint32_t> result;
      const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices;
        Microsoft::WRL::ComPtr<IMMDeviceCollection> endpoints;
        UINT count = 0;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) &&
            SUCCEEDED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &endpoints)) &&
            SUCCEEDED(endpoints->GetCount(&count))) {
          for (UINT i = 0; i < count; ++i) {
            Microsoft::WRL::ComPtr<IMMDevice> endpoint;
            Microsoft::WRL::ComPtr<IAudioSessionManager2> manager;
            Microsoft::WRL::ComPtr<IAudioSessionEnumerator> sessions;
            int total = 0;
            if (FAILED(endpoints->Item(i, &endpoint)) ||
                FAILED(endpoint->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                          reinterpret_cast<void **>(manager.GetAddressOf()))) ||
                FAILED(manager->GetSessionEnumerator(&sessions)) || FAILED(sessions->GetCount(&total)))
              continue;
            for (int j = 0; j < total; ++j) {
              Microsoft::WRL::ComPtr<IAudioSessionControl> control;
              Microsoft::WRL::ComPtr<IAudioSessionControl2> session;
              AudioSessionState state = AudioSessionStateExpired;
              DWORD pid = 0;
              if (SUCCEEDED(sessions->GetSession(j, &control)) && SUCCEEDED(control.As(&session)) &&
                  SUCCEEDED(session->GetState(&state)) && state != AudioSessionStateExpired &&
                  SUCCEEDED(session->GetProcessId(&pid)) && pid)
                result.push_back(pid);
            }
          }
        }
      }
      if (SUCCEEDED(com)) CoUninitialize();
      return result;
    }

    /**
     * Follows the selected application on its own normal-priority thread, once per second.
     * The audio thread only compares a generation counter, so process scans never delay capture.
     */
    class watcher {
    public:
      explicit watcher(std::string executable) :
          executable(std::move(executable)), stop_event(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        // The first answer is computed here, before any sample is taken: never start unprotected.
        current = poll(choice {0, 0, true}).value_or(choice {0, 0, true});
        if (stop_event) thread = std::thread([this] { run(); });
      }

      ~watcher() {
        if (stop_event) SetEvent(stop_event);
        if (thread.joinable()) thread.join();
        if (stop_event) CloseHandle(stop_event);
      }

      /** Copy the latest choice when it differs from what the caller has seen. */
      bool changed(unsigned &seen, choice &out) {
        if (generation.load(std::memory_order_acquire) == seen) return false;
        std::lock_guard lock(mutex);
        out = current;
        seen = generation.load(std::memory_order_relaxed);
        return true;
      }

      choice now() {
        std::lock_guard lock(mutex);
        return current;
      }

    private:
      std::optional<choice> poll(const choice &previous) {
        const auto processes = snapshots.read();
        if (!processes) return std::nullopt;  // Keep the last decision on a transient system error.
        return beam::audio_exclusion::choose(*processes, executable, previous, audible_processes);
      }

      void run() {
        while (WaitForSingleObject(stop_event, 1000) == WAIT_TIMEOUT) {
          const auto previous = now();
          const auto next = poll(previous);
          if (!next || *next == previous) continue;
          std::lock_guard lock(mutex);
          current = *next;
          generation.fetch_add(1, std::memory_order_release);
        }
      }

      const std::string executable;
      beam::process_snapshot::reader snapshots;
      HANDLE stop_event;
      std::thread thread;
      std::mutex mutex;
      choice current;
      std::atomic<unsigned> generation {1};
    };

    class selected_mic final : public mic_t {
    public:
      selected_mic(std::string executable, unsigned channels, unsigned sample_rate,
        std::function<std::unique_ptr<mic_t>()> unfiltered) :
        executable(executable), channels(channels), rate(sample_rate), unfiltered(std::move(unfiltered)),
        follow(std::move(executable)) {}

      ~selected_mic() override {
        normal.reset();
        filtered.stop();
        if (mmcss_task) AvRevertMmThreadCharacteristics(mmcss_task);
      }

      capture_e sample(std::vector<float> &out) override {
        choice next;
        const bool changed = follow.changed(seen, next);
        const auto now = clock::now();
        if (changed || (retry && now >= retry_at)) apply(changed ? next : target, now);
        if (target.blocked || retry) {
          Sleep(20);  // Never spin at critical priority, and never fall back to unprotected audio.
          return capture_e::timeout;
        }
        if (normal) {
          // The original backend's own results (including default device changes) go to the original loop.
          return normal->sample(out);
        }
        const auto hr = filtered.sample(out);
        if (hr == S_OK) return capture_e::ok;
        if (hr == S_FALSE) return capture_e::timeout;
        filtered.stop();
        retry = true;
        retry_at = clock::now() + std::chrono::seconds(1);
        BOOST_LOG(warning) << "Beam audio exclusion: capture interrupted (" << hr << "); retrying without endpoint fallback";
        return capture_e::timeout;
      }

    private:
      void apply(const choice &next, clock::time_point now) {
        normal.reset();
        filtered.stop();
        if (mmcss_task) AvRevertMmThreadCharacteristics(mmcss_task);
        mmcss_task = nullptr;
        const bool logged = retry && next == target;
        target = next;
        retry = false;
        if (target.blocked) {
          BOOST_LOG(warning) << "Beam audio exclusion: several " << executable
            << " instances play audio; audio paused rather than capturing an excluded application";
        } else if (target.id) {
          const auto hr = filtered.start(target.id, channels, rate, true, target.created);
          if (FAILED(hr)) {
            if (!logged) BOOST_LOG(error) << "Beam audio exclusion: activation failed (" << hr << "); audio paused";
            retry = true;
            retry_at = now + std::chrono::seconds(5);
          } else {
            DWORD index = 0;
            mmcss_task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &index);
            BOOST_LOG(info) << "Beam audio exclusion: " << executable << " process tree excluded in "
              << filtered.activation_ms() << " ms; all playback devices captured";
          }
        } else {
          normal = unfiltered();
          retry = !normal;
          if (retry) retry_at = now + std::chrono::seconds(5);
          BOOST_LOG(info) << "Beam audio exclusion: " << executable << " not running; using original endpoint capture";
        }
      }

      const std::string executable;
      const unsigned channels, rate;
      std::function<std::unique_ptr<mic_t>()> unfiltered;
      beam::process_loopback::capture filtered;
      std::unique_ptr<mic_t> normal;
      watcher follow;
      unsigned seen = 0;  ///< Generation 0 never exists, so the first sample applies the first choice.
      choice target;
      bool retry = false;
      clock::time_point retry_at {};
      HANDLE mmcss_task = nullptr;
    };
  }

  bool supported() { return beam::process_loopback::supported(); }

  std::vector<std::string> applications() {
    std::set<std::string> names;
    beam::process_snapshot::reader snapshots;
    if (const auto processes = snapshots.read())
      for (const auto &p : *processes)
        if (beam::audio_exclusion::valid(p.executable)) names.insert(p.executable);
    return {names.begin(), names.end()};
  }

  std::vector<std::string> audible_applications() {
    std::set<std::string> names;
    beam::process_snapshot::reader snapshots;
    const auto processes = snapshots.read();
    if (!processes) return {};
    const auto playing = audible_processes();
    for (const auto &p : *processes)
      if (std::find(playing.begin(), playing.end(), p.id) != playing.end() && beam::audio_exclusion::valid(p.executable))
        names.insert(p.executable);
    return {names.begin(), names.end()};
  }

  std::unique_ptr<mic_t> microphone(const std::string &executable, unsigned channels,
    unsigned sample_rate, unsigned frame_size, std::function<std::unique_ptr<mic_t>()> unfiltered) {
    if (!supported() || !beam::audio_exclusion::valid(executable) || frame_size == 0 || frame_size > 4800 ||
        sample_rate != 48000 || (channels != 2 && channels != 6 && channels != 8)) {
      BOOST_LOG(error) << "Beam audio exclusion: unsupported Windows version, configuration or format; audio disabled";
      return nullptr;
    }
    return std::make_unique<selected_mic>(executable, channels, sample_rate, std::move(unfiltered));
  }
}

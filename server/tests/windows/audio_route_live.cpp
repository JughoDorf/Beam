// Read-only endpoint/session inspection: no capture, playback, device changes or Beam service.
#include "src/platform/windows/routed_audio.h"
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <thread>
int main(int argc, char **argv) {
  using beam::audio_route::status;
  const auto app = argc > 1 ? argv[1] : "beam-route-absent-fixture.exe";
  const auto expected = argc > 1 ? status::application_on_capture : status::ready;
  if (beam::routed_audio::inspect("Beam.exe", "bad") != status::unavailable)
    throw std::runtime_error("invalid endpoint accepted");
  const auto endpoints = beam::routed_audio::devices();
  unsigned checked = 0;
  for (const auto &endpoint : endpoints) {
    if (!beam::audio_route::valid_device(endpoint.id) || endpoint.name.empty())
      throw std::runtime_error("invalid endpoint metadata");
    if (endpoint.is_default) {
      if (beam::routed_audio::inspect(app, endpoint.id) != expected)
        throw std::runtime_error("default endpoint inspection failed");
#ifdef BEAM_RUST_HOST
      const auto app_name = audio_text(app);
      const auto wrong = audio_text("{0.0.0.00000000}.{7b62d3ec-c69a-4058-b746-7387034116ad}");
      if (beam_audio_route_inspect(app_name, wrong) != static_cast<std::uint32_t>(status::wrong_device))
        throw std::runtime_error("wrong default endpoint accepted");
      std::unique_ptr<beam_audio_route_watch, decltype(&beam_audio_route_close)> monitor(
        beam_audio_route_start(app_name, audio_text(endpoint.id)), beam_audio_route_close);
      if (!monitor) throw std::runtime_error("default endpoint monitor did not start");
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (beam_audio_route_read(monitor.get()) != static_cast<std::uint32_t>(expected)) {
        if (std::chrono::steady_clock::now() >= deadline)
          throw std::runtime_error("default endpoint monitor did not report the expected routing");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
#endif
      ++checked;
    }
  }
  if (argc > 1 && checked != 1) throw std::runtime_error("no default endpoint for the test application");
  std::printf("READ-ONLY AUDIO ROUTING PASS: %zu endpoints, %u default checked\n", endpoints.size(), checked);
}

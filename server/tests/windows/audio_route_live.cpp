// Read-only endpoint/session inspection: no capture, playback, device changes or Beam service.
#include "src/platform/windows/routed_audio.h"
#include <cstdio>
#include <stdexcept>
int main() {
  using beam::audio_route::status;
  if (beam::routed_audio::inspect("Beam.exe", "bad") != status::unavailable)
    throw std::runtime_error("invalid endpoint accepted");
  const auto endpoints = beam::routed_audio::devices();
  unsigned checked = 0;
  for (const auto &endpoint : endpoints) {
    if (!beam::audio_route::valid_device(endpoint.id) || endpoint.name.empty())
      throw std::runtime_error("invalid endpoint metadata");
    if (endpoint.is_default) {
      if (beam::routed_audio::inspect("beam-route-absent-fixture.exe", endpoint.id) != status::ready)
        throw std::runtime_error("default endpoint inspection failed");
      ++checked;
    }
  }
  std::printf("READ-ONLY AUDIO ROUTING PASS: %zu endpoints, %u default checked\n", endpoints.size(), checked);
}

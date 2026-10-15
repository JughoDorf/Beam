/** @file Optional native application exclusion. No audio drivers or device routing changes. */
#pragma once
#include <memory>
#include <functional>
#include <string>
#include <vector>

namespace platf {
  class mic_t;
  namespace process_audio {
    /** Eligible Windows build (updated Windows 10 2004+, Windows 11); activation checks API availability. */
    bool supported();
    /** Executable names running in the server's interactive session; no paths or command lines. */
    std::vector<std::string> applications();
    /** The subset of applications() that currently own an audio session on a playback device. */
    std::vector<std::string> audible_applications();
    /** Original endpoint capture, guarded by read-only checks of an explicit split-device setup. */
    std::unique_ptr<mic_t> routed_microphone(const std::string &executable, const std::string &capture_device,
      std::function<std::unique_ptr<mic_t>()> unfiltered);
    /** Capture that leaves out @p executable's process tree; @p unfiltered builds the original endpoint capture. */
    std::unique_ptr<mic_t> microphone(const std::string &executable, unsigned channels,
      unsigned sample_rate, unsigned frame_size, std::function<std::unique_ptr<mic_t>()> unfiltered);
  }
}

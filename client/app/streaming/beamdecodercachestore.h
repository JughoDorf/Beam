#pragma once

#include "beamdecodercache.h"

#include <memory>

// Beam: decoder probe cache kept in the client's settings (registry or portable INI).
namespace BeamDecoderCacheStore {
// The cache of this system, or nullptr when unsupported or disabled with BEAM_DECODER_CACHE=0.
std::unique_ptr<BeamDecoderCache> load();
// Writes only when entries changed.
void save(BeamDecoderCache& cache);
// Beam version, OS build, GPUs with driver versions, displays with position/rotation/HDR state.
std::string systemFingerprint();
// Default playback endpoint and its mix channel count (empty if unknown): keys the audio test.
std::string defaultAudioEndpoint();
// A Vulkan-capable window restored hardware decoding on this exact system.
bool needsVulkanWindow(const std::string& fingerprint);
void rememberVulkanWindow(const std::string& fingerprint);
}

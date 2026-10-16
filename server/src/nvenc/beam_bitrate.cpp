/**
 * @file src/nvenc/beam_bitrate.cpp
 * @brief Optional live bitrate control. Initial presets and frame references are retained.
 */
#include "nvenc_base.h"
#include "src/logging.h"
#include <algorithm>

namespace nvenc {
  bool nvenc_base::set_network_bitrate(int kbps) {
    if (!encoder || !nvenc || !nvenc->nvEncReconfigureEncoder || kbps <= 0 || kbps > 1000000) return false;
    auto config = beam_rate_config;
    const uint64_t initial = config.rcParams.averageBitRate;
    if (!initial) return false;
    const uint64_t target = uint64_t(kbps) * 1000;
    auto scale = [&](uint32_t value) -> uint32_t {
      return value ? uint32_t(std::max<uint64_t>(1, uint64_t(value) * target / initial)) : 0;
    };
    config.rcParams.averageBitRate = uint32_t(target);
    config.rcParams.maxBitRate = scale(beam_rate_config.rcParams.maxBitRate);
    config.rcParams.vbvBufferSize = scale(beam_rate_config.rcParams.vbvBufferSize);
    config.rcParams.vbvInitialDelay = scale(beam_rate_config.rcParams.vbvInitialDelay);
    NV_ENC_RECONFIGURE_PARAMS update {};
    update.version = min_struct_version(NV_ENC_RECONFIGURE_PARAMS_VER);
    update.reInitEncodeParams = beam_rate_init;
    update.reInitEncodeParams.encodeConfig = &config;
    // No reset, forced IDR, new resolution, frame rate, references or preset.
    update.resetEncoder = 0;
    update.forceIDR = 0;
    if (nvenc_failed(nvenc->nvEncReconfigureEncoder(encoder, &update))) {
      BOOST_LOG(warning) << "NvEnc: live bitrate change rejected: " << last_nvenc_error_string;
      return false;
    }
    return true;
  }
}

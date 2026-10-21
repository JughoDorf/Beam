/** Optional periodic intra refresh. IDR/RFI semantics remain client compatible. */
#pragma once

#include <ffnvcodec/nvEncodeAPI.h>
#include "nvenc_config.h"

namespace nvenc {
  inline bool valid_intra_refresh(int period, int count) {
    return period >= 3 && period <= 300 && count >= 2 && count < period;
  }

  template<class Caps>
  bool apply_intra_refresh(NV_ENC_CONFIG &codec, const nvenc_config &settings, int format, Caps &&caps) {
    if (!settings.intra_refresh || !valid_intra_refresh(settings.intra_refresh_period, settings.intra_refresh_count) ||
        codec.frameIntervalP != 1 || format < 0 || format > 2) return false;
    if (!caps(NV_ENC_CAPS_SUPPORT_INTRA_REFRESH)) return false;

    const auto apply = [&](auto &config) {
      config.enableIntraRefresh = 1;
      config.intraRefreshPeriod = settings.intra_refresh_period;
      config.intraRefreshCnt = settings.intra_refresh_count;
    };
    switch (format) {
      case 0:
        apply(codec.encodeCodecConfig.h264Config);
        codec.encodeCodecConfig.h264Config.singleSliceIntraRefresh = caps(NV_ENC_CAPS_SINGLE_SLICE_INTRA_REFRESH) ? 1 : 0;
        break;
      case 1:
        apply(codec.encodeCodecConfig.hevcConfig);
        codec.encodeCodecConfig.hevcConfig.singleSliceIntraRefresh = caps(NV_ENC_CAPS_SINGLE_SLICE_INTRA_REFRESH) ? 1 : 0;
        break;
      case 2:
        apply(codec.encodeCodecConfig.av1Config);
        break;
    }
    return true;
  }

  struct intra_refresh_result {
    NVENCSTATUS status;
    bool active;
    bool fallback;
  };

  // Initialization only. A driver rejecting the optional mode gets exactly one
  // retry with the original codec configuration. No per-frame work or queue.
  template<class Caps, class Initialize>
  intra_refresh_result initialize_intra_refresh(NV_ENC_INITIALIZE_PARAMS &init, NV_ENC_CONFIG &codec,
                                               const nvenc_config &settings, int format, Caps &&caps, Initialize &&initialize) {
    const auto original = codec;
    const bool applied = apply_intra_refresh(codec, settings, format, caps);
    auto status = initialize(&init);
    if (status != NV_ENC_SUCCESS && applied) {
      codec = original;
      status = initialize(&init);
      return {status, false, true};
    }
    return {status, applied && status == NV_ENC_SUCCESS, false};
  }
}

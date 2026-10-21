#include "src/nvenc/nvenc_intra_refresh.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

static void require(bool ok, const char *why) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}
static NV_ENC_CONFIG original_config(int format) {
  NV_ENC_CONFIG c {};
  c.version = NV_ENC_CONFIG_VER;
  c.gopLength = NVENC_INFINITE_GOPLENGTH;
  c.frameIntervalP = 1;
  c.rcParams.averageBitRate = 14000000;
  c.rcParams.vbvBufferSize = 233333;
  c.rcParams.enableLookahead = 0;
  if (format == 0) c.encodeCodecConfig.h264Config.maxNumRefFrames = 5;
  if (format == 1) c.encodeCodecConfig.hevcConfig.maxNumRefFramesInDPB = 5;
  if (format == 2) c.encodeCodecConfig.av1Config.maxNumRefFramesInDPB = 8;
  return c;
}
static bool same(const NV_ENC_CONFIG &a, const NV_ENC_CONFIG &b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }
static bool enabled(const NV_ENC_CONFIG &c, int format, unsigned period, unsigned count) {
  if (format == 0) return c.encodeCodecConfig.h264Config.enableIntraRefresh && c.encodeCodecConfig.h264Config.intraRefreshPeriod == period && c.encodeCodecConfig.h264Config.intraRefreshCnt == count;
  if (format == 1) return c.encodeCodecConfig.hevcConfig.enableIntraRefresh && c.encodeCodecConfig.hevcConfig.intraRefreshPeriod == period && c.encodeCodecConfig.hevcConfig.intraRefreshCnt == count;
  return c.encodeCodecConfig.av1Config.enableIntraRefresh && c.encodeCodecConfig.av1Config.intraRefreshPeriod == period && c.encodeCodecConfig.av1Config.intraRefreshCnt == count;
}
int main() {
  nvenc::nvenc_config settings;
  for (int format : {0,1,2}) {
    auto codec = original_config(format), original = codec;
    NV_ENC_INITIALIZE_PARAMS init {};
    init.version = NV_ENC_INITIALIZE_PARAMS_VER;
    init.encodeConfig = &codec;
    init.frameRateNum = 120; init.frameRateDen = 1;
    init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    int queries = 0, calls = 0;
    auto caps = [&](NV_ENC_CAPS) { ++queries; return 1; };
    auto initialize = [&](NV_ENC_INITIALIZE_PARAMS *p) {
      ++calls;
      require(p == &init && p->encodeConfig == &codec, "initialization keeps the original owner/pointer");
      require(p->frameRateNum == 120 && p->tuningInfo == NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, "refresh must not change FPS or tuning");
      return NV_ENC_SUCCESS;
    };
    settings.intra_refresh = false;
    auto result = nvenc::initialize_intra_refresh(init, codec, settings, format, caps, initialize);
    require(calls == 1 && queries == 0 && !result.active && !result.fallback && same(codec, original), "default path is byte-identical with no capability query");

    settings.intra_refresh = true;
    result = nvenc::initialize_intra_refresh(init, codec, settings, format, caps, initialize);
    require(result.active && !result.fallback && result.status == NV_ENC_SUCCESS && enabled(codec, format, 16, 4), "supported codec gets 16/4");
    require(codec.rcParams.averageBitRate == 14000000 && codec.rcParams.vbvBufferSize == 233333 && codec.gopLength == NVENC_INFINITE_GOPLENGTH && codec.frameIntervalP == 1, "refresh preserves rate control, GOP, and no B frames");
    settings.intra_refresh_period = 30; settings.intra_refresh_count = 6;
    codec = original;
    result = nvenc::initialize_intra_refresh(init, codec, settings, format, caps, initialize);
    require(result.active && enabled(codec, format, 30, 6), "custom wave timings reach the driver");
    settings.intra_refresh_period = 16; settings.intra_refresh_count = 4;

    codec = original; calls = queries = 0;
    result = nvenc::initialize_intra_refresh(init, codec, settings, format,
      [&](NV_ENC_CAPS) { ++queries; return 0; }, initialize);
    require(calls == 1 && queries == 1 && !result.active && !result.fallback && same(codec, original), "unsupported/query-failed GPU keeps all original fields");

    // A rejection must restore all fields, including the existing HEVC client mode.
    if (format == 1) {
      codec.encodeCodecConfig.hevcConfig.enableIntraRefresh = 1;
      codec.encodeCodecConfig.hevcConfig.intraRefreshPeriod = 300;
      codec.encodeCodecConfig.hevcConfig.intraRefreshCnt = 299;
    }
    auto fallback = codec; calls = 0;
    result = nvenc::initialize_intra_refresh(init, codec, settings, format, caps,
      [&](NV_ENC_INITIALIZE_PARAMS *p) {
        require(p->encodeConfig == &codec, "fallback pointer stays attached to owned config");
        if (++calls == 1) {
          require(enabled(*p->encodeConfig, format, 16, 4), "first attempt uses requested mode");
          return NV_ENC_ERR_INVALID_PARAM;
        }
        require(same(codec, fallback), "fallback restores the entire original codec config");
        return NV_ENC_SUCCESS;
      });
    require(calls == 2 && result.fallback && !result.active && result.status == NV_ENC_SUCCESS, "driver rejection falls back exactly once");
    calls = 0;
    result = nvenc::initialize_intra_refresh(init, codec, settings, format, caps,
      [&](NV_ENC_INITIALIZE_PARAMS *) { ++calls; return NV_ENC_ERR_UNSUPPORTED_PARAM; });
    require(calls == 2 && result.fallback && result.status == NV_ENC_ERR_UNSUPPORTED_PARAM && same(codec, fallback), "two failures propagate without retry loop");
    settings.intra_refresh = false; calls = 0;
    result = nvenc::initialize_intra_refresh(init, codec, settings, format, caps,
      [&](NV_ENC_INITIALIZE_PARAMS *) { ++calls; return NV_ENC_ERR_OUT_OF_MEMORY; });
    require(calls == 1 && !result.fallback, "ordinary initialization error is not retried");
  }
  settings.intra_refresh = true;
  int unexpected_queries = 0;
  auto unexpected_caps = [&](NV_ENC_CAPS) { ++unexpected_queries; return 1; };
  for (auto pair : std::vector<std::pair<int,int>>{{0,4},{1,1},{2,2},{16,0},{16,1},{16,16},{16,17},{301,4},{-1,4}}) {
    auto codec = original_config(0), original = codec;
    settings.intra_refresh_period = pair.first; settings.intra_refresh_count = pair.second;
    require(!nvenc::apply_intra_refresh(codec,settings,0,unexpected_caps) && same(codec,original) && unexpected_queries == 0, "invalid timings never query driver or alter config");
  }
  settings.intra_refresh_period = 16; settings.intra_refresh_count = 4;
  auto codec = original_config(0); codec.frameIntervalP = 2; auto original = codec;
  require(!nvenc::apply_intra_refresh(codec,settings,0,unexpected_caps) && same(codec,original) && unexpected_queries == 0, "B frames cannot silently defeat refresh");
  codec = original_config(0); original = codec;
  require(!nvenc::apply_intra_refresh(codec,settings,3,unexpected_caps) && same(codec,original) && unexpected_queries == 0, "unknown codec remains untouched");
  require(nvenc::apply_intra_refresh(codec,settings,0,[](NV_ENC_CAPS cap) { return cap == NV_ENC_CAPS_SUPPORT_INTRA_REFRESH; }) &&
          enabled(codec,0,16,4) && !codec.encodeCodecConfig.h264Config.singleSliceIntraRefresh, "no single-slice capability uses supported multi-slice refresh");
  std::puts("PASS: H264/HEVC/AV1, supported/unsupported caps, 16/4 and custom timing, unchanged default/legacy modes, exact one-shot fallback and fatal failures");
}

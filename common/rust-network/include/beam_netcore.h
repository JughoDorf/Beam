#ifndef BEAM_NETCORE_H
#define BEAM_NETCORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BeamNetController BeamNetController;

/* Convert the full transport budget to the target video encoder rate. */
int32_t beam_net_encoder_kbps(int32_t budget_kbps, int32_t fec_percent, int32_t audio_kbps);

typedef struct {
  int32_t rtt_ms;
  int32_t received_frames;
  int32_t lost_frames;
  int32_t decode_us;
  uint32_t poor;
} BeamNetSample;

/* One controller per stream. The caller serializes access and frees it here. */
BeamNetController *beam_net_controller_new(int32_t ceiling_kbps, int32_t fps, uint32_t quality_guard);
BeamNetController *beam_net_controller_new_with_start(int32_t ceiling_kbps, int32_t fps, uint32_t quality_guard, int32_t initial_kbps);
void beam_net_controller_free(BeamNetController *controller);
int32_t beam_net_controller_update(BeamNetController *controller, BeamNetSample sample, uint64_t now_ms, uint32_t allow_recovery);
int32_t beam_net_controller_observe_path(BeamNetController *controller, int32_t spread_ms, int32_t missing_permille, int32_t fec_ceiling, uint64_t now_ms);

typedef struct {
  int32_t budget_kbps;
  int32_t limit_fps;
} BeamNetStreamTarget;

/* Apply the complete stream policy under the same per-stream serialization. */
BeamNetStreamTarget beam_net_controller_feedback(BeamNetController *controller, BeamNetSample sample, uint64_t now_ms, uint32_t rate_unresponsive);

typedef struct {
  uint64_t next_ns;
  uint64_t period_ns;
  int32_t fps;
  uint32_t armed;
} BeamNetFrameAdmission;

typedef struct {
  int64_t next_ns;
  uint32_t pending;
  uint32_t reserved;
} BeamNetKeyframeRecovery;

/* Encoder thread only. Initialize admission to zero, and recovery to {INT64_MIN, 0, 0}. */
uint64_t beam_net_frame_admission_wait_ns(BeamNetFrameAdmission *gate, uint64_t now_ns, int32_t fps);
void beam_net_frame_admission_sent(BeamNetFrameAdmission *gate, uint64_t now_ns);
uint32_t beam_net_keyframe_ready(const BeamNetKeyframeRecovery *gate, int64_t now_ns);
void beam_net_keyframe_submitted(BeamNetKeyframeRecovery *gate, int64_t now_ns);

typedef struct {
  uint32_t stream;
  uint32_t last_frame;
  uint32_t have_frame;
  uint32_t complete_frame;
} BeamNetFrameObserver;

typedef struct {
  uint32_t new_frame;
  uint32_t received;
  uint32_t lost;
} BeamNetFrameDelta;

/* Zero-initialize the observer and call only from the stream's receive thread. */
BeamNetFrameDelta beam_net_observe_frame(BeamNetFrameObserver *observer, uint32_t stream, uint32_t frame_index, uint32_t complete);

#ifdef __cplusplus
}
#endif

#endif

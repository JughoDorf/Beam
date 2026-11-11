#ifndef BEAM_NETCORE_H
#define BEAM_NETCORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BeamNetController BeamNetController;

typedef struct {
  int32_t rtt_ms;
  int32_t received_frames;
  int32_t lost_frames;
  int32_t decode_us;
  uint32_t poor;
} BeamNetSample;

/* One controller per stream. The caller serializes access and frees it here. */
BeamNetController *beam_net_controller_new(int32_t ceiling_kbps, int32_t fps, uint32_t quality_guard);
void beam_net_controller_free(BeamNetController *controller);
int32_t beam_net_controller_update(BeamNetController *controller, BeamNetSample sample, uint64_t now_ms, uint32_t allow_recovery);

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

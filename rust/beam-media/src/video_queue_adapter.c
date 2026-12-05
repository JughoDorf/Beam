#include "Limelight-internal.h"
#include <stddef.h>

static_assert(sizeof(RTP_PACKET) == 12 && sizeof(NV_VIDEO_PACKET) == 16 &&
    sizeof(SS_FRAME_FEC_STATUS) == 21,
    "Update Rust video queue wire and statistics layouts");

typedef struct {
    int packet_size;
    int format;
    int version[3];
    bool encrypted;
    bool sunshine;
    bool rfi;
} BeamVideoSetup;

static_assert(offsetof(BeamVideoSetup, encrypted) == 20 && sizeof(BeamVideoSetup) == 24 &&
    MAX_RTP_HEADER_SIZE == 16 && UDP_RECV_POLL_TIMEOUT_MS == 100 && sizeof(SS_PING) == 20 &&
    sizeof(ENC_VIDEO_HEADER) == 32 && offsetof(SS_PING, payload) == 0 &&
    ML_ERROR_NO_VIDEO_TRAFFIC == -100 && ML_ERROR_NO_VIDEO_FRAME == -101,
    "Update Rust video stream sizes and error codes");

BeamVideoSetup beam_video_setup(void) {
    return (BeamVideoSetup) {
        .packet_size = StreamConfig.packetSize,
        .format = NegotiatedVideoFormat,
        .version = {AppVersionQuad[0], AppVersionQuad[1], AppVersionQuad[2]},
        .encrypted = (EncryptionFeaturesEnabled & SS_ENC_VIDEO) != 0,
        .sunshine = IS_SUNSHINE(),
        .rfi = isReferenceFrameInvalidationEnabled(),
    };
}

int beam_video_setup_renderer(void* decoder) {
    return VideoCallbacks.setup(NegotiatedVideoFormat, StreamConfig.width, StreamConfig.height,
        StreamConfig.fps, decoder, 0);
}

void beam_video_start_renderer(void) { VideoCallbacks.start(); }
void beam_video_stop_renderer(void) { VideoCallbacks.stop(); }
void beam_video_cleanup_renderer(void) { VideoCallbacks.cleanup(); }

SOCKET beam_video_open_socket(int receive_buffer) {
    return bindUdpSocket(RemoteAddr.ss_family, &LocalAddr, AddrLen, receive_buffer, SOCK_QOS_TYPE_VIDEO);
}


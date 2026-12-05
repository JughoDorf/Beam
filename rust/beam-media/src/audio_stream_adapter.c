#include "Limelight-internal.h"

static_assert(sizeof(RTP_PACKET) == 12 && sizeof(AudioPingPayload) == 20 &&
    UDP_RECV_POLL_TIMEOUT_MS == 100, "Update Rust audio stream layout");

SOCKET beam_audio_open_socket(void) {
    return bindUdpSocket(RemoteAddr.ss_family, &LocalAddr, AddrLen, 0, SOCK_QOS_TYPE_AUDIO);
}

int beam_audio_setup_renderer(void) {
    OPUS_MULTISTREAM_CONFIGURATION config = HighQualitySurroundEnabled
        ? HighQualityOpusConfig : NormalQualityOpusConfig;
    config.samplesPerFrame = 48 * AudioPacketDuration;
    return AudioCallbacks.init(StreamConfig.audioConfiguration, &config, NULL, 0);
}

void beam_audio_start_renderer(void) { AudioCallbacks.start(); }
void beam_audio_stop_renderer(void) { AudioCallbacks.stop(); }
void beam_audio_cleanup_renderer(void) { AudioCallbacks.cleanup(); }

void beam_audio_play_packet(char* packet, int length) {
    AudioCallbacks.decodeAndPlaySample(packet, length);
}

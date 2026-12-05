#include "Limelight-internal.h"
#include "sdp.h"

static_assert(sizeof(ENC_VIDEO_HEADER) == 32
    && SS_ENC_CONTROL_V2 == 1 && SS_ENC_VIDEO == 2 && SS_ENC_AUDIO == 4
    && ENCFLG_AUDIO == 1 && ENCFLG_VIDEO == 2
    && (ML_FF_FEC_STATUS | ML_FF_SESSION_ID_V1) == 3
    && HIGH_AUDIO_BITRATE_THRESHOLD == 15000 && LOW_AUDIO_BITRATE_TRESHOLD == 5000,
    "Update the Rust SDP protocol constants");
static_assert(sizeof(OPUS_MULTISTREAM_CONFIGURATION) == 28
    && offsetof(OPUS_MULTISTREAM_CONFIGURATION, mapping) == 20,
    "Update the Rust SDP audio layout");

char* getSdpPayloadForStreamConfig(int rtspClientVersion, int* length) {
    char address[URLSAFESTRING_LEN];
    addrToUrlSafeString(&RemoteAddr, address, sizeof(address));
    BeamSdpConfig config = {
        .rtsp_version = rtspClientVersion,
        .ipv6 = RemoteAddr.ss_family != AF_INET,
        .remote = StreamConfig.streamingRemotely == STREAM_CFG_REMOTE,
        .video_port = VideoPortNumber,
        .rtsp_port = RtspPortNumber,
        .width = StreamConfig.width,
        .height = StreamConfig.height,
        .fps = StreamConfig.fps,
        .packet_size = StreamConfig.packetSize,
        .bitrate = StreamConfig.bitrate,
        .refresh_x100 = StreamConfig.clientRefreshRateX100,
        .video_format = NegotiatedVideoFormat,
        .client_encryption = StreamConfig.encryptionFlags,
        .supported_encryption = EncryptionFeaturesSupported,
        .requested_encryption = EncryptionFeaturesRequested,
        .audio_channels = CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(StreamConfig.audioConfiguration),
        .audio_mask = CHANNEL_MASK_FROM_AUDIO_CONFIGURATION(StreamConfig.audioConfiguration),
        .colorspace = StreamConfig.colorSpace,
        .color_range = StreamConfig.colorRange,
        .slices = (uint8_t)(VideoCallbacks.capabilities >> 24),
        .decoder_rfi = isReferenceFrameInvalidationSupportedByDecoder(),
        .hq_surround_supported = HighQualitySurroundSupported,
        .slow_audio = (AudioCallbacks.capabilities & CAPABILITY_SLOW_OPUS_DECODER) != 0,
        .arbitrary_audio_duration = (AudioCallbacks.capabilities & CAPABILITY_SUPPORTS_ARBITRARY_AUDIO_DURATION) != 0,
    };
    memcpy(config.version, AppVersionQuad, sizeof(config.version));
    BeamSdpAnnouncement result;
    char* payload = beam_sdp_announce(&config, address, malloc, &result);
    if (payload != NULL) {
        StreamConfig.packetSize = result.packet_size;
        EncryptionFeaturesEnabled = result.encryption;
        AudioPacketDuration = result.audio_duration;
        HighQualitySurroundEnabled = result.high_quality_audio;
        AudioEncryptionEnabled = result.audio_encrypted;
        *length = result.length;
    }
    return payload;
}

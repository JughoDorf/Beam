#pragma once

typedef struct {
    int version[4];
    int rtsp_version;
    bool ipv6, remote;
    uint16_t video_port, rtsp_port;
    int width, height, fps, packet_size, bitrate, refresh_x100;
    uint32_t video_format, client_encryption, supported_encryption, requested_encryption;
    uint32_t audio_channels, audio_mask;
    int colorspace, color_range;
    uint8_t slices;
    bool decoder_rfi, hq_surround_supported, slow_audio, arbitrary_audio_duration;
} BeamSdpConfig;

typedef struct {
    int length, packet_size;
    uint32_t encryption;
    int audio_duration;
    bool high_quality_audio, audio_encrypted;
} BeamSdpAnnouncement;

typedef struct {
    uint32_t video_format, features, encryption_supported, encryption_requested;
    bool reference_invalidation, high_quality_surround;
    OPUS_MULTISTREAM_CONFIGURATION normal, high;
} BeamSdpDescription;

char* beam_sdp_announce(const BeamSdpConfig* config, const char* address,
    void* (*allocate)(size_t), BeamSdpAnnouncement* output);
bool beam_sdp_describe(const uint8_t* payload, size_t length, uint32_t client_formats,
    uint32_t host_formats, uint32_t channels, BeamSdpDescription* output);

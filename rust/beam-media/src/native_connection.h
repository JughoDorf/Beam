#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const char *address;
    const char *app_version;
    const char *rtsp_url;
    int32_t codec_modes;
    int32_t width, height, fps, bitrate, packet_size, network_mode;
    int32_t client_audio;
    int32_t audio_configuration;
    int32_t desktop_control;
    int32_t gamepad;
    const uint8_t *key, *iv;
    bool retry_on_startup_loss;
} beam_connection;

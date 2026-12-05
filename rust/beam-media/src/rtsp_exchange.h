#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef bool (*BeamRtspResponse)(void *, char *, int);
typedef bool (*BeamRtspCancel)(void);
typedef struct {
    uint16_t port;
    uint8_t ping[16];
    uint32_t connect_data;
} BeamRtspSetup;
typedef struct {
    void *context;
    bool (*describe)(void *, const uint8_t *, int);
    int (*setup)(uint8_t, const BeamRtspSetup *);
    uint8_t *(*sdp)(int *);
    void (*free_sdp)(uint8_t *);
    BeamRtspCancel cancelled;
} BeamRtspSessionHooks;

bool beam_rtsp_transact_tcp(const struct sockaddr_storage *address, int address_len, const uint8_t *input,
    int input_len, const uint8_t key[16], uint32_t sequence, int connect_seconds, int io_seconds,
    BeamRtspCancel cancelled, BeamRtspResponse parse, void *context, int *error);
int beam_rtsp_start_session(const struct sockaddr_storage *address, int address_len,
    const char *host, const char *target, const uint8_t key[16], const BeamRtspSessionHooks *hooks);

#pragma once

typedef struct {
    int16_t idr;
    int16_t invalidate;
    int16_t loss_stats;
    bool periodic;
    bool sunshine;
    bool references;
} BeamRecoveryConfig;

BeamRecoveryConfig beam_recovery_config(void);
int beam_recovery_send(int16_t type, const uint8_t* payload, int16_t length,
    uint8_t channel, uint32_t flags, bool more, bool discard_reply);
bool beam_recovery_has_video(void);

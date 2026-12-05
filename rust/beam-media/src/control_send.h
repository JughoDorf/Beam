#pragma once

typedef struct {
    BeamControlCipher* cipher;
    bool encrypted;
    bool sunshine;
} BeamControlSendConfig;

BeamControlSendConfig beam_control_send_config(void);
void beam_control_send_lock(void);
void beam_control_send_unlock(void);
int beam_control_queue_packet(ENetPacket*, uint8_t);
int beam_control_service_send(void);
bool beam_control_send_pending(ENetPacket*);
void beam_control_report_send_delay(void);

bool beam_control_send_enet(int16_t, int16_t, const void*, uint8_t, uint32_t, bool);

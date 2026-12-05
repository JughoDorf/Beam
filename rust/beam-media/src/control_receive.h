#pragma once

typedef struct {
    uint16_t types[13];
    bool enet;
    bool encrypted;
    bool control_v2;
    bool sunshine;
} BeamControlReceiveConfig;

typedef struct {
    void* packet;
    const uint8_t* data;
    size_t length;
    uint32_t wait_ms;
    int error;
    bool draining;
    bool intercepted;
} BeamControlPoll;

BeamControlReceiveConfig beam_control_receive_config(void);
void beam_control_poll(BeamControlPoll* poll);
void beam_control_wait(uint32_t timeout_ms);
void beam_control_end_drain(void);
void beam_control_drop_peer(void);
void beam_control_release_packet(void* packet);
bool beam_control_recent_rtt(uint32_t* rtt, uint32_t* variance, uint32_t max_age_ms);

bool beam_control_uses_enet(void);
uint16_t beam_control_enet_port(void);
int beam_control_open(bool use_enet);
int beam_control_connect_poll(uint32_t timeout_ms, int* socket_error);
void beam_control_confirm_peer(void);
int beam_control_send_start(bool second);
void beam_control_abort_open(bool confirmed);

#pragma once

int beam_control_tcp_open(const struct sockaddr_storage*, int length);
int beam_control_tcp_send(uint16_t kind, int16_t length, const void* payload, bool expect_reply);
void beam_control_tcp_close(void);

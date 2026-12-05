#pragma once

#include <cstdint>

#include <WinSock2.h>

extern "C" {
struct beam_qos_status {
  uint32_t error;
  int32_t connect_error;
  int32_t disconnect_error;
  bool mapped;
};

void *beam_qos_add(SOCKET socket, const SOCKADDR *address, int32_t length, int32_t media, beam_qos_status *status);
uint32_t beam_qos_remove(void *flow);
}

#pragma once

SOCKET beam_rust_udp_bind(int family, const struct sockaddr_storage *local, int length, int receive_buffer);

// Native measurement regression: failed sends must never look like delivered packets.
// Build in an owned test directory with ws2_32.lib and winmm.lib; no Beam process is launched.
#define main beam_udp_impair_forwarder_main
#include "udp_impair.cpp"
#undef main

int main(int argc, char **argv) {
  WSADATA wsa {};
  if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 1;
  Stats stats;
  char packet[12] {};
  const unsigned char header = 0x90;
  std::memcpy(packet, &header, 1);
  for (const unsigned sequence : {65534u, 65535u, 0u, 3u, 1u, 3u, 4u}) {
    packet[2] = char(sequence >> 8); packet[3] = char(sequence);
    observeRtp(packet, sizeof packet, stats);
  }
  if (stats.rtpPackets != 7 || stats.rtpGaps != 1 || stats.estimatedMissing != 2 ||
      stats.duplicates != 1 || stats.reordered != 1) return 2;
  observeRtp(packet, 2, stats);
  packet[0] = 0;
  observeRtp(packet, sizeof packet, stats);
  if (stats.unknownPackets != 2 || stats.rtpPackets != 7) return 3;

  sockaddr_in destination {};
  destination.sin_family = AF_INET; destination.sin_port = htons(9);
  inet_pton(AF_INET, "127.0.0.1", &destination.sin_addr);
  if (forwardPacket(INVALID_SOCKET, packet, sizeof packet, destination, stats, true) ||
      stats.sendErrors != 1 || stats.serverSendDrops != 1 || stats.clientSendDrops ||
      stats.forwarded || stats.bytes || !stats.lastSendError) return 4;
  if (receivePacket(INVALID_SOCKET, packet, sizeof packet, nullptr, stats) != SOCKET_ERROR ||
      stats.receiveErrors != 1 || !stats.lastReceiveError) return 5;

  SOCKET receiver = udp(0), sender = udp(0);
  if (receiver == INVALID_SOCKET || sender == INVALID_SOCKET) return 6;
  observeBuffers(receiver, stats.frontReceiveBuffer, stats.frontSendBuffer, stats);
  if (stats.bufferQueryErrors || stats.frontReceiveBuffer <= 0 || stats.frontSendBuffer <= 0) return 7;
  // An empty nonblocking socket is normal, not a receive error.
  if (receivePacket(receiver, packet, sizeof packet, nullptr, stats) != SOCKET_ERROR || stats.receiveErrors != 1) return 8;
  int length = sizeof destination;
  if (getsockname(receiver, reinterpret_cast<sockaddr *>(&destination), &length)) return 9;
  if (!forwardPacket(sender, packet, sizeof packet, destination, stats, true)) return 10;
  WSAPOLLFD ready {receiver, POLLRDNORM, 0};
  if (WSAPoll(&ready, 1, 1000) != 1) return 11;
  if (receivePacket(receiver, packet, sizeof packet, nullptr, stats) != sizeof packet ||
      stats.forwarded != 1 || stats.bytes != sizeof packet || stats.sendErrors != 1) return 12;
  if (!forwardPacket(sender, packet, sizeof packet, destination, stats, false) ||
      stats.clientForwarded != 1 || stats.clientBytes != sizeof packet || stats.forwarded != 1) return 13;
  closesocket(sender); closesocket(receiver); WSACleanup();
  if (argc == 2) writeStats(argv[1], stats, "clean", 1.0);
  std::puts("PASS native forwarder: RTP wrap/gap/duplicate/reorder, unknown input, real socket errors/buffers and successful-only accounting");
  return 0;
}

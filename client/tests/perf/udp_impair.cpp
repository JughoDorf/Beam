// Native UDP impairment forwarder for Beam's loopback test fixtures (never production traffic).
//
//   udp_impair.exe --front 47009 --back 48009 --profile wifi5 --seed 7 --stats C:/Temp/x.json [--impair]
//
// The client sends to 127.0.0.1:<front>; packets go unchanged to the disposable server on
// 127.0.0.1:<back>. Server->client packets are delayed/dropped only with --impair (video).
// Order is preserved (FIFO, like a router queue or a Wi-Fi retransmission stall); payloads are
// never modified. Built for 1 Gbit/s-class packet rates where the Python relay falls behind.
//
//   cl /nologo /O2 /std:c++17 /EHsc /W4 client\tests\perf\udp_impair.cpp /Fe:udp_impair.exe /link ws2_32.lib winmm.lib
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include "impairment_schedule.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <vector>

namespace {

/// One network condition. Times in seconds, rates in bit/s.
struct Profile {
  double capacity = 0;        ///< bottleneck rate; 0 = unlimited
  double queueLimit = 0.05;   ///< bottleneck queue before tail drop
  double delay = 0;           ///< constant one-way delay added
  double stallEvery[2] = {0, 0};   ///< random interval between Wi-Fi-like stalls (0 = none)
  double stallLength[2] = {0, 0};  ///< stall duration range: packets wait, order kept
  double lossEnter = 0;       ///< Gilbert-Elliott: per-packet chance to enter a loss burst
  double lossStay = 0;        ///< chance that the next packet in a burst is also lost
  double stepAt = -1, stepFor = 0, stepDelay = 0;  ///< route change: extra delay window
  bool scheduledCapacity = false, serviceOutage = false;  ///< New deterministic profiles only.
};

bool profileByName(const std::string &name, Profile &p) {
  if (name == "clean") return true;
  if (name == "lan1g") { p.capacity = 940e6; p.queueLimit = 0.004; p.delay = 0.0003; return true; }
  if (name == "lan100") { p.capacity = 95e6; p.queueLimit = 0.02; p.delay = 0.0005; return true; }
  if (name == "wifi5") {  // good 5 GHz Wi-Fi: short stalls and rare loss bursts
    p.capacity = 400e6; p.queueLimit = 0.03; p.delay = 0.002;
    p.stallEvery[0] = 2; p.stallEvery[1] = 8; p.stallLength[0] = 0.015; p.stallLength[1] = 0.060;
    p.lossEnter = 0.0005; p.lossStay = 0.6; return true;
  }
  if (name == "wifi-busy") {  // congested Wi-Fi: longer stalls, more bursts
    p.capacity = 90e6; p.queueLimit = 0.05; p.delay = 0.003;
    p.stallEvery[0] = 1.5; p.stallEvery[1] = 5; p.stallLength[0] = 0.040; p.stallLength[1] = 0.180;
    p.lossEnter = 0.002; p.lossStay = 0.7; return true;
  }
  if (name == "bufferbloat") { p.capacity = 40e6; p.queueLimit = 0.300; p.delay = 0.005; return true; }
  if (name == "route-switch") {  // +40 ms for 10 s starting at 20 s, otherwise LAN 1 Gbit/s
    p.capacity = 940e6; p.queueLimit = 0.004; p.stepAt = 20; p.stepFor = 10; p.stepDelay = 0.040; return true;
  }
  if (name == "capacity-step" || name == "capacity-step-stall") {
    p.capacity = 100e6; p.queueLimit = 0.050; p.delay = 0.003;
    p.scheduledCapacity = true; p.serviceOutage = name == "capacity-step-stall"; return true;
  }
  return false;
}

double now() {
  static LARGE_INTEGER frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
  LARGE_INTEGER counter;
  QueryPerformanceCounter(&counter);
  return double(counter.QuadPart) / double(frequency.QuadPart);
}

SOCKET udp(uint16_t port) {
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return s;
  int buffer = 8 * 1024 * 1024;
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buffer), sizeof buffer);
  setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buffer), sizeof buffer);
  // An ICMP port-unreachable must not turn into WSAECONNRESET on later reads.
  BOOL off = FALSE;
  DWORD returned = 0;
  WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, nullptr, 0, &returned, nullptr, nullptr);
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  if (bind(s, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0) {
    closesocket(s);
    return INVALID_SOCKET;
  }
  u_long nonblocking = 1;
  ioctlsocket(s, FIONBIO, &nonblocking);
  return s;
}

struct Packet {
  double due;
  std::vector<char> data;
};

struct Stats {
  uint64_t fromClient = 0, fromServer = 0, forwarded = 0, bytes = 0;
  uint64_t clientForwarded = 0, clientBytes = 0;
  uint64_t lostBurst = 0, droppedQueue = 0, stalled = 0, stalls = 0, rtpGaps = 0;
  uint64_t rtpPackets = 0, unknownPackets = 0, duplicates = 0, reordered = 0, estimatedMissing = 0;
  uint64_t sendErrors = 0, sendWouldBlock = 0, receiveErrors = 0, pollErrors = 0, bufferQueryErrors = 0;
  uint64_t serverSendDrops = 0, clientSendDrops = 0, noClientDrops = 0;
  uint64_t queuedPackets = 0, queuedBytes = 0, peakQueuedPackets = 0, peakQueuedBytes = 0;
  int lastSendError = 0, lastReceiveError = 0, frontReceiveBuffer = 0, frontSendBuffer = 0;
  int backReceiveBuffer = 0, backSendBuffer = 0, lastSequence = -1;
  double maxQueueDelay = 0, maxExtraDelay = 0, maxSendLateness = 0;
  bool scheduledCapacity = false, serviceOutage = false;
  double activeCapacity = 0;
  uint64_t drainBudgetHits = 0;
};

/// Observe ingress before intentional drops; gaps are estimates, never proof of loss-free delivery.
void observeRtp(const char *data, int size, Stats &stats) {
  if (size < 12 || static_cast<unsigned char>(data[0]) != 0x90 || data[1] != 0) {
    ++stats.unknownPackets; return;
  }
  ++stats.rtpPackets;
  const int sequence = (static_cast<unsigned char>(data[2]) << 8) | static_cast<unsigned char>(data[3]);
  if (stats.lastSequence >= 0) {
    const unsigned delta = unsigned(sequence - stats.lastSequence) & 0xffff;
    if (!delta) { ++stats.duplicates; return; }
    if (delta > 0x8000) { ++stats.reordered; return; }
    if (delta > 1) { ++stats.rtpGaps; stats.estimatedMissing += delta - 1; }
  }
  stats.lastSequence = sequence;
}

/// A failed nonblocking send is an unintentional test-fixture drop, not a forwarded packet.
bool forwardPacket(SOCKET socket, const char *data, int size, const sockaddr_in &to, Stats &stats, bool toClient) {
  const int sent = sendto(socket, data, size, 0, reinterpret_cast<const sockaddr *>(&to), sizeof to);
  if (sent != size) {
    ++stats.sendErrors; stats.lastSendError = sent == SOCKET_ERROR ? WSAGetLastError() : WSAEMSGSIZE;
    if (toClient) ++stats.serverSendDrops; else ++stats.clientSendDrops;
    if (stats.lastSendError == WSAEWOULDBLOCK) ++stats.sendWouldBlock;
    return false;
  }
  if (toClient) { ++stats.forwarded; stats.bytes += size; }
  else { ++stats.clientForwarded; stats.clientBytes += size; }
  return true;
}

int receivePacket(SOCKET socket, char *data, int size, sockaddr_in *from, Stats &stats) {
  int length = sizeof(sockaddr_in);
  const int n = recvfrom(socket, data, size, 0, reinterpret_cast<sockaddr *>(from), from ? &length : nullptr);
  if (n == SOCKET_ERROR) {
    const int error = WSAGetLastError();
    if (error != WSAEWOULDBLOCK) { ++stats.receiveErrors; stats.lastReceiveError = error; }
  }
  return n;
}

void observeBuffers(SOCKET socket, int &receive, int &send, Stats &stats) {
  int length = sizeof receive;
  if (getsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char *>(&receive), &length)) ++stats.bufferQueryErrors;
  length = sizeof send;
  if (getsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char *>(&send), &length)) ++stats.bufferQueryErrors;
}

void writeStats(const std::string &path, const Stats &s, const std::string &profile, double elapsed) {
  if (path.empty()) return;
  const std::string temp = path + ".tmp";
  FILE *f = std::fopen(temp.c_str(), "wb");
  if (!f) return;
  std::fprintf(f,
               "{\"profile\":\"%s\",\"elapsed_s\":%.3f,\"client_packets\":%llu,\"server_packets\":%llu,"
               "\"forwarded\":%llu,\"forwarded_bytes\":%llu,\"lost_in_bursts\":%llu,\"dropped_queue\":%llu,"
               "\"stalled_packets\":%llu,\"stalls\":%llu,\"rtp_sequence_gaps\":%llu,\"max_queue_delay_ms\":%.2f,"
               "\"max_extra_delay_ms\":%.2f,",
               profile.c_str(), elapsed, (unsigned long long) s.fromClient, (unsigned long long) s.fromServer,
               (unsigned long long) s.forwarded, (unsigned long long) s.bytes, (unsigned long long) s.lostBurst,
               (unsigned long long) s.droppedQueue, (unsigned long long) s.stalled, (unsigned long long) s.stalls,
               (unsigned long long) s.rtpGaps, s.maxQueueDelay * 1000, s.maxExtraDelay * 1000);
  // Keep the old fields for earlier receipts, and add explicit accounting/validity evidence.
  std::fprintf(f,
               "\"stats_version\":2,\"client_forwarded\":%llu,\"client_forwarded_bytes\":%llu,"
               "\"rtp_ingress_packets\":%llu,\"unrecognized_ingress_packets\":%llu,\"rtp_duplicates\":%llu,"
               "\"rtp_reordered\":%llu,\"rtp_estimated_missing_packets\":%llu,"
               "\"send_errors\":%llu,\"send_would_block_drops\":%llu,\"receive_errors\":%llu,\"poll_errors\":%llu,"
               "\"server_send_drops\":%llu,\"client_send_drops\":%llu,\"no_client_drops\":%llu,"
               "\"buffer_query_errors\":%llu,\"last_send_error\":%d,\"last_receive_error\":%d,"
               "\"front_receive_buffer\":%d,\"front_send_buffer\":%d,\"back_receive_buffer\":%d,\"back_send_buffer\":%d,"
               "\"queued_packets\":%llu,\"queued_bytes\":%llu,\"peak_queued_packets\":%llu,\"peak_queued_bytes\":%llu,"
               "\"max_send_lateness_ms\":%.2f,\"scheduled_capacity\":%s,\"service_outage_enabled\":%s,"
               "\"active_capacity_bps\":%.0f,\"ingress_drain_budget_hits\":%llu}\n",
               (unsigned long long) s.clientForwarded, (unsigned long long) s.clientBytes,
               (unsigned long long) s.rtpPackets, (unsigned long long) s.unknownPackets, (unsigned long long) s.duplicates,
               (unsigned long long) s.reordered, (unsigned long long) s.estimatedMissing,
               (unsigned long long) s.sendErrors, (unsigned long long) s.sendWouldBlock,
               (unsigned long long) s.receiveErrors, (unsigned long long) s.pollErrors,
               (unsigned long long) s.serverSendDrops, (unsigned long long) s.clientSendDrops, (unsigned long long) s.noClientDrops,
               (unsigned long long) s.bufferQueryErrors, s.lastSendError, s.lastReceiveError,
               s.frontReceiveBuffer, s.frontSendBuffer, s.backReceiveBuffer, s.backSendBuffer,
               (unsigned long long) s.queuedPackets, (unsigned long long) s.queuedBytes,
               (unsigned long long) s.peakQueuedPackets, (unsigned long long) s.peakQueuedBytes,
               s.maxSendLateness * 1000, s.scheduledCapacity ? "true" : "false", s.serviceOutage ? "true" : "false",
               s.activeCapacity, (unsigned long long) s.drainBudgetHits);
  std::fclose(f);
  MoveFileExA(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

}  // namespace

int main(int argc, char **argv) {
  uint16_t frontPort = 0, backPort = 0;
  std::string profileName = "clean", statsPath;
  unsigned seed = 1;
  bool impair = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const char *value = i + 1 < argc ? argv[i + 1] : "";
    if (arg == "--front") frontPort = uint16_t(std::atoi(value)), ++i;
    else if (arg == "--back") backPort = uint16_t(std::atoi(value)), ++i;
    else if (arg == "--profile") profileName = value, ++i;
    else if (arg == "--seed") seed = unsigned(std::strtoul(value, nullptr, 10)), ++i;
    else if (arg == "--stats") statsPath = value, ++i;
    else if (arg == "--impair") impair = true;
  }
  Profile profile;
  if (!frontPort || !backPort || !profileByName(profileName, profile)) {
    std::fprintf(stderr, "usage: --front PORT --back PORT [--profile clean|lan1g|lan100|wifi5|wifi-busy|"
                         "bufferbloat|route-switch|capacity-step|capacity-step-stall] [--seed N] [--stats FILE] [--impair]\n");
    return 2;
  }
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  timeBeginPeriod(1);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  SOCKET front = udp(frontPort), back = udp(0);
  if (front == INVALID_SOCKET || back == INVALID_SOCKET) {
    std::fprintf(stderr, "cannot bind 127.0.0.1:%u\n", frontPort);
    return 1;
  }
  sockaddr_in server = {};
  server.sin_family = AF_INET;
  server.sin_port = htons(backPort);
  inet_pton(AF_INET, "127.0.0.1", &server.sin_addr);
  sockaddr_in client = {};
  bool haveClient = false;

  std::mt19937_64 random(seed);
  std::uniform_real_distribution<double> unit(0.0, 1.0);
  auto between = [&](const double range[2]) { return range[0] + (range[1] - range[0]) * unit(random); };
  Stats stats;
  std::deque<Packet> queue;
  double started = -1, nextFree = 0, stallStart = -1, stallEnd = -1, nextStall = -1, lastDue = 0, lastStats = 0;
  bool inBurst = false;
  std::vector<char> buffer(65536);
  const bool video = impair;
  beam::measurement::capacity_schedule_t schedule(profile.serviceOutage);
  stats.scheduledCapacity = video && profile.scheduledCapacity; stats.serviceOutage = video && profile.serviceOutage;
  observeBuffers(front, stats.frontReceiveBuffer, stats.frontSendBuffer, stats);
  observeBuffers(back, stats.backReceiveBuffer, stats.backSendBuffer, stats);

  for (;;) {
    // Wait for data or the next due packet; 1 ms timer resolution is enough at 120 FPS.
    WSAPOLLFD fds[2] = {{front, POLLRDNORM, 0}, {back, POLLRDNORM, 0}};
    int timeout = 20;
    if (!queue.empty()) {
      const double wait = queue.front().due - now();
      timeout = wait <= 0 ? 0 : int(std::ceil(wait * 1000));
      if (timeout > 20) timeout = 20;
    }
    if (WSAPoll(fds, 2, timeout) == SOCKET_ERROR) ++stats.pollErrors;
    // Drain the client side first: control/feedback is never impaired.
    unsigned clientDrain = 0;
    for (;;) {
      // New schedules must still dispatch due packets under sustained ingress.
      // Preserve the original read-loop behavior for all legacy profiles.
      if (profile.scheduledCapacity && clientDrain++ >= 256) { ++stats.drainBudgetHits; break; }
      sockaddr_in from = {};
      const int n = receivePacket(front, buffer.data(), int(buffer.size()), &from, stats);
      if (n < 0) break;
      client = from;
      haveClient = true;
      ++stats.fromClient;
      forwardPacket(back, buffer.data(), n, server, stats, false);
    }
    unsigned serverDrain = 0;
    for (;;) {
      if (profile.scheduledCapacity && serverDrain++ >= 256) { ++stats.drainBudgetHits; break; }
      const int n = receivePacket(back, buffer.data(), int(buffer.size()), nullptr, stats);
      if (n < 0) break;
      ++stats.fromServer;
      if (!haveClient) { ++stats.noClientDrops; continue; }
      const double t0 = now();
      if (!video) {
        forwardPacket(front, buffer.data(), n, client, stats, true);
        continue;
      }
      if (started < 0) {
        started = t0;
        nextStall = profile.stallEvery[1] > 0 ? t0 + between(profile.stallEvery) : -1;
      }
      // Moonlight RTP header: sequence number observed before any impairment.
      observeRtp(buffer.data(), n, stats);
      if (profile.scheduledCapacity) {
        const auto packet = schedule.offer(t0 - started, static_cast<std::size_t>(n));
        if (!packet.accepted) { ++stats.droppedQueue; continue; }
        const double due = started + packet.finish + profile.delay;
        if (packet.queued_seconds > stats.maxQueueDelay) stats.maxQueueDelay = packet.queued_seconds;
        if (due - t0 > stats.maxExtraDelay) stats.maxExtraDelay = due - t0;
        queue.push_back({due, std::vector<char>(buffer.begin(), buffer.begin() + n)});
        ++stats.queuedPackets; stats.queuedBytes += n;
        if (stats.queuedPackets > stats.peakQueuedPackets) stats.peakQueuedPackets = stats.queuedPackets;
        if (stats.queuedBytes > stats.peakQueuedBytes) stats.peakQueuedBytes = stats.queuedBytes;
        continue;
      }
      // Loss bursts (Gilbert-Elliott).
      inBurst = inBurst ? unit(random) < profile.lossStay : unit(random) < profile.lossEnter;
      if (inBurst) {
        ++stats.lostBurst;
        continue;
      }
      double due = t0 + profile.delay;
      if (profile.stepAt >= 0 && t0 - started >= profile.stepAt && t0 - started < profile.stepAt + profile.stepFor)
        due += profile.stepDelay;
      // Bottleneck: serialization at the capacity, tail drop beyond the queue limit.
      if (profile.capacity > 0) {
        const double free = nextFree > t0 ? nextFree : t0;
        if (free - t0 > profile.queueLimit) {
          ++stats.droppedQueue;
          continue;
        }
        nextFree = free + n * 8.0 / profile.capacity;
        if (nextFree - t0 > stats.maxQueueDelay) stats.maxQueueDelay = nextFree - t0;
        due += nextFree - t0;
      }
      // Wi-Fi-like stall: everything waits until it ends.
      if (nextStall > 0 && t0 >= nextStall) {
        stallStart = t0;
        stallEnd = t0 + between(profile.stallLength);
        nextStall = stallEnd + between(profile.stallEvery);
        ++stats.stalls;
      }
      if (t0 < stallEnd && t0 >= stallStart) {
        if (stallEnd > due) due = stallEnd;
        ++stats.stalled;
      }
      if (due < lastDue) due = lastDue;  // FIFO
      lastDue = due;
      if (due - t0 > stats.maxExtraDelay) stats.maxExtraDelay = due - t0;
      queue.push_back({due, std::vector<char>(buffer.begin(), buffer.begin() + n)});
      ++stats.queuedPackets; stats.queuedBytes += n;
      if (stats.queuedPackets > stats.peakQueuedPackets) stats.peakQueuedPackets = stats.queuedPackets;
      if (stats.queuedBytes > stats.peakQueuedBytes) stats.peakQueuedBytes = stats.queuedBytes;
    }
    const double t = now();
    while (!queue.empty() && queue.front().due <= t) {
      const auto &packet = queue.front();
      if (t - packet.due > stats.maxSendLateness) stats.maxSendLateness = t - packet.due;
      forwardPacket(front, packet.data.data(), int(packet.data.size()), client, stats, true);
      --stats.queuedPackets; stats.queuedBytes -= packet.data.size();
      queue.pop_front();
    }
    if (t - lastStats >= 1.0) {
      lastStats = t;
      if (stats.scheduledCapacity) stats.activeCapacity = schedule.capacity(started < 0 ? 0 : t - started);
      writeStats(statsPath, stats, profileName, started < 0 ? 0 : t - started);
    }
  }
}
